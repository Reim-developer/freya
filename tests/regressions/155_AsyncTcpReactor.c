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
   at the outermost block_on_task exit; and cancel racing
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
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "FROM std IMPORT tcp\n"
        "PRIVATE ASYNCHRONOUS FUNCTION echo(IMMUTABLE VALUE listener: tcp::TcpListener) RETURNS IMMUTABLE VALUE Future OF (Result OF void AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = AWAIT listener.accept_asynchronous() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE bytes: ARRAY OF integer = AWAIT stream.read_bytes_asynchronous(64) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE sent: integer = AWAIT stream.write_bytes_asynchronous(bytes) OTHERWISE ERROR\n"
        "\tprint(sent)\n"
        "\tstream.close()\n"
        "\tRETURN Success()\n"
        "END FUNCTION echo\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE server: Task OF (Result OF void AND string)  = spawn_task(echo(listener))\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = AWAIT tcp::TcpStream::connect_asynchronous(\"localhost\", port) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE sent: integer = AWAIT stream.write_asynchronous(\"ping\") OTHERWISE ERROR\n"
        "\tprint(sent)\n"
        "\tIMMUTABLE VALUE VARIABLE first: string = AWAIT stream.read_asynchronous(2) OTHERWISE ERROR\n"
        "\tprint(first)\n"
        "\tIMMUTABLE VALUE VARIABLE rest: string = stream.read(64) OTHERWISE ERROR\n"
        "\tprint(rest)\n"
        "\tstream.close()\n"
        "\tstream.close()\n"
        "\tIMMUTABLE VALUE VARIABLE served: Result OF void AND string = AWAIT server\n"
        "\tprint(served.is_success())\n"
        "\tlistener.close()\n"
        "\tRETURN Success(\"done\")\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()).value_or(\"failed\"))\n"
        "END FUNCTION main\n",
        "4\n4\npi\nng\ntrue\ndone\n");

    /* Cancelled accept takes no connection; closing a
       stream fails its pending read; stale handles fail. */
    expect_output(
        "FROM std IMPORT tcp\n"
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION accept_once(IMMUTABLE VALUE listener: tcp::TcpListener) RETURNS IMMUTABLE VALUE Future OF (Result OF tcp::TcpStream AND string):\n"
        "\tRETURN AWAIT listener.accept_asynchronous()\n"
        "END FUNCTION accept_once\n"
        "PRIVATE ASYNCHRONOUS FUNCTION read_once(IMMUTABLE VALUE stream: tcp::TcpStream) RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tRETURN AWAIT stream.read_asynchronous(64)\n"
        "END FUNCTION read_once\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE pending: Task OF (Result OF tcp::TcpStream AND string) = spawn_task(accept_once(listener))\n"
        "\tAWAIT asynchronous::sleep(50)\n"
        "\tprint(pending.cancel())\n"
        "\tdetach_task(pending)\n"
        "\tAWAIT asynchronous::sleep(50)\n"
        "\tIMMUTABLE VALUE VARIABLE server: Task OF (Result OF tcp::TcpStream AND string) = spawn_task(accept_once(listener))\n"
        "\tIMMUTABLE VALUE VARIABLE client: tcp::TcpStream = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE accepted: Result OF tcp::TcpStream AND string = AWAIT server\n"
        "\tprint(accepted.is_success())\n"
        "\tIMMUTABLE VALUE VARIABLE pending_read: Task OF (Result OF string AND string) = spawn_task(read_once(client))\n"
        "\tAWAIT asynchronous::sleep(50)\n"
        "\tclient.close()\n"
        "\tclient.close()\n"
        "\tIMMUTABLE VALUE VARIABLE read_result: Result OF string AND string = AWAIT pending_read\n"
        "\tprint(read_result.is_failure())\n"
        "\tIMMUTABLE VALUE VARIABLE stale: Result OF string AND string = AWAIT client.read_asynchronous(64)\n"
        "\tprint(stale.is_failure())\n"
        "\tIMMUTABLE VALUE VARIABLE bad_count: Result OF string AND string = AWAIT client.read_asynchronous(-1)\n"
        "\tprint(bad_count.is_failure())\n"
        "\tlistener.close()\n"
        "\tlistener.close()\n"
        "\tRETURN Success(\"done\")\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()).value_or(\"failed\"))\n"
        "END FUNCTION main\n",
        "true\ntrue\ntrue\ntrue\ntrue\ndone\n");

    /* Full duplex: a write waits for buffer space while a
       read waits on the same stream; the read lands, the
       write cancels, and the stream closes clean. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "FROM std IMPORT tcp\n"
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION write_loop(IMMUTABLE VALUE stream: tcp::TcpStream, IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tMUTABLE VALUE VARIABLE rounds: integer = 0\n"
        "\tWHILE rounds LESS THAN 64:\n"
        "\t\tIMMUTABLE VALUE VARIABLE chunk: Result OF integer AND string = AWAIT stream.write_asynchronous(text)\n"
        "\t\tIF chunk.is_failure():\n"
        "\t\t\tRETURN \"fail\"\n"
        "\t\tEND\n"
        "\t\tBIND rounds + 1 TO rounds\n"
        "\tEND\n"
        "\tRETURN \"sent\"\n"
        "END FUNCTION write_loop\n"
        "PRIVATE ASYNCHRONOUS FUNCTION read_once(IMMUTABLE VALUE stream: tcp::TcpStream) RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tRETURN AWAIT stream.read_asynchronous(64)\n"
        "END FUNCTION read_once\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE client: tcp::TcpStream = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE accepted: tcp::TcpStream = AWAIT listener.accept_asynchronous() OTHERWISE ERROR\n"
        "\tMUTABLE VALUE VARIABLE big: string = \"0123456789abcdef\"\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20:\n"
        "\t\tBIND big + big TO big\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE pending_write: Task OF string = spawn_task(write_loop(client, big))\n"
        "\tIMMUTABLE VALUE VARIABLE pending_read: Task OF (Result OF string AND string) = spawn_task(read_once(client))\n"
        "\tAWAIT asynchronous::sleep(100)\n"
        "\tprint(pending_write.is_done())\n"
        "\tprint(accepted.write(\"hello\").value_or(-1))\n"
        "\tIMMUTABLE VALUE VARIABLE reply: Result OF string AND string = AWAIT pending_read\n"
        "\tprint(reply.value_or(\"failed\"))\n"
        "\tprint(pending_write.cancel())\n"
        "\tAWAIT asynchronous::sleep(100)\n"
        "\tprint(pending_write.is_done())\n"
        "\tdetach_task(pending_write)\n"
        "\tclient.close()\n"
        "\taccepted.close()\n"
        "\tlistener.close()\n"
        "\tRETURN Success(\"done\")\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()).value_or(\"failed\"))\n"
        "END FUNCTION main\n",
        "false\n5\nhello\ntrue\ntrue\ndone\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 15000);

    /* Concurrent echo clients on one listener. */
    expect_output(
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "FROM std IMPORT tcp\n"
        "PRIVATE ASYNCHRONOUS FUNCTION echo_one(IMMUTABLE VALUE listener: tcp::TcpListener) RETURNS IMMUTABLE VALUE Future OF (Result OF void AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = AWAIT listener.accept_asynchronous() OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE bytes: ARRAY OF integer = AWAIT stream.read_bytes_asynchronous(64) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE sent: integer = AWAIT stream.write_bytes_asynchronous(bytes) OTHERWISE ERROR\n"
        "\tstream.close()\n"
        "\tRETURN Success()\n"
        "END FUNCTION echo_one\n"
        "PRIVATE ASYNCHRONOUS FUNCTION client_one(IMMUTABLE VALUE port: integer, IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE Future OF (Result OF boolean AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE sent: integer = AWAIT stream.write_bytes_asynchronous(ARRAY value, 255, 0 END) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE bytes: ARRAY OF integer = AWAIT stream.read_bytes_asynchronous(64) OTHERWISE ERROR\n"
        "\tstream.close()\n"
        "\tRETURN Success(sent EQUAL 3 AND bytes AT 0 EQUAL value AND bytes AT 1 EQUAL 255 AND bytes AT 2 EQUAL 0)\n"
        "END FUNCTION client_one\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF (Result OF integer AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tMUTABLE VALUE VARIABLE servers: ARRAY OF (Task OF (Result OF void AND string))  = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE clients: ARRAY OF (Task OF (Result OF boolean AND string))  = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 16:\n"
        "\t\tservers.push(spawn_task(echo_one(listener)))\n"
        "\t\tclients.push(spawn_task(client_one(port, i)))\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE ok_count: integer = 0\n"
        "\tFOR IMMUTABLE VALUE task: Task OF (Result OF boolean AND string)  IN clients:\n"
        "\t\tIF (AWAIT task).value_or(FALSE):\n"
        "\t\t\tBIND ok_count + 1 TO ok_count\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tFOR IMMUTABLE VALUE task: Task OF (Result OF void AND string)  IN servers:\n"
        "\t\tIMMUTABLE VALUE VARIABLE served: Result OF void AND string = AWAIT task\n"
        "\t\tprint(served.is_success())\n"
        "\tEND\n"
        "\tlistener.close()\n"
        "\tRETURN Success(ok_count)\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()).value_or(-1))\n"
        "END FUNCTION main\n",
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n16\n");

    /* Deadline expiry through the test seam: a read with no
       peer data times out with the documented text, and the
       stream stays usable afterwards. */
    freya_vm_tcp_async_set_timeout_for_test(200);
    timespec_get(&start, TIME_UTC);
    {
        RunResult result = run_source(
            "FROM std::asynchronous IMPORT block_on_task\n"
            "FROM std IMPORT tcp\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
            "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
            "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
            "\tIMMUTABLE VALUE VARIABLE client: tcp::TcpStream = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port) OTHERWISE ERROR\n"
            "\tIMMUTABLE VALUE VARIABLE accepted: tcp::TcpStream = AWAIT listener.accept_asynchronous() OTHERWISE ERROR\n"
            "\tIMMUTABLE VALUE VARIABLE timed: Result OF string AND string = AWAIT client.read_asynchronous(64)\n"
            "\tMATCH timed:\n"
            "\t\tCASE Success(IMMUTABLE VALUE text):\n"
            "\t\t\tprint(\"unexpected\")\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tprint(accepted.write(\"late\").value_or(-1))\n"
            "\tIMMUTABLE VALUE VARIABLE reply: string = AWAIT client.read_asynchronous(64) OTHERWISE ERROR\n"
            "\tprint(reply)\n"
            "\tclient.close()\n"
            "\taccepted.close()\n"
            "\tlistener.close()\n"
            "\tRETURN Success(\"done\")\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()).value_or(\"failed\"))\n"
            "END FUNCTION main\n");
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
        "FROM std IMPORT tcp\n"
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION connect_once(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tIMMUTABLE VALUE VARIABLE result: Result OF tcp::TcpStream AND string = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)\n"
        "\tMATCH result:\n"
        "\t\tCASE Success(IMMUTABLE VALUE stream):\n"
        "\t\t\tstream.close()\n"
        "\t\t\tRETURN \"connected\"\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tRETURN message\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION connect_once\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tIMMUTABLE VALUE VARIABLE pending: Task OF string = spawn_task(connect_once(port))\n"
        "\tAWAIT asynchronous::sleep(100)\n"
        "\tprint(pending.cancel())\n"
        "\tAWAIT asynchronous::sleep(100)\n"
        "\tprint(pending.is_done())\n"
        "\tdetach_task(pending)\n"
        "\tRETURN \"done\"\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run(%d)))\n"
        "END FUNCTION main\n",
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
        "FROM std::asynchronous IMPORT block_on_task\n"
        "FROM std IMPORT tcp\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tIMMUTABLE VALUE VARIABLE result: Result OF tcp::TcpStream AND string = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)\n"
        "\tMATCH result:\n"
        "\t\tCASE Success(IMMUTABLE VALUE stream):\n"
        "\t\t\tstream.close()\n"
        "\t\t\tRETURN \"connected\"\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tRETURN message\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run(%d)))\n"
        "END FUNCTION main\n",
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

    /* Detached operations pending at the outermost block_on_task
       exit drop with their tasks; the VM then destroys with
       no armed wait left, promptly. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "FROM std IMPORT tcp\n"
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION accept_once(IMMUTABLE VALUE listener: tcp::TcpListener) RETURNS IMMUTABLE VALUE Future OF (Result OF tcp::TcpStream AND string):\n"
        "\tDEFER print(\"defer accept\")\n"
        "\tRETURN AWAIT listener.accept_asynchronous()\n"
        "END FUNCTION accept_once\n"
        "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(10)\n"
        "\tRETURN 7\n"
        "END FUNCTION quick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tMUTABLE VALUE VARIABLE pending: ARRAY OF (Task OF (Result OF tcp::TcpStream AND string)) = ARRAY END\n"
        "\tpending.push(spawn_task(accept_once(listener)))\n"
        "\tdetach_task(pending AT 0)\n"
        "\tprint(block_on_task(quick()))\n"
        "\tprint((pending AT 0).is_done())\n"
        "\tlistener.close()\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION main\n",
        "defer accept\n"
        "7\n"
        "true\n"
        "main done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    /* Peer reset: the read surfaces a Failure or an empty
       end-of-stream read depending on platform, never a
       hang and never invented data. */
    {
        ResetServer server;
        TEST_ASSERT_TRUE(reset_server_start(&server));
        snprintf(
            source, sizeof source,
            "FROM std IMPORT tcp\n"
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT block_on_task\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
            "\tIMMUTABLE VALUE VARIABLE client: tcp::TcpStream = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port) OTHERWISE ERROR\n"
            "\tAWAIT asynchronous::sleep(100)\n"
            "\tIMMUTABLE VALUE VARIABLE result: Result OF string AND string = AWAIT client.read_asynchronous(64)\n"
            "\tclient.close()\n"
            "\tMATCH result:\n"
            "\t\tCASE Success(IMMUTABLE VALUE text):\n"
            "\t\t\tIF text EQUAL EMPTY STRING:\n"
            "\t\t\t\tRETURN Success(\"reset-empty\")\n"
            "\t\t\tEND\n"
            "\t\t\tRETURN Success(\"reset-data\")\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tRETURN Success(\"reset-failure\")\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run(%d)).value_or(\"failed\"))\n"
            "END FUNCTION main\n",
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

    /* A detached hostname connect dropped at block_on_task exit:
       resolution work is cancelled or discarded, no stream
       is created, and VM destroy does not wait on it. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "FROM std IMPORT tcp\n"
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION connect_once(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF (Result OF tcp::TcpStream AND string):\n"
        "\tDEFER print(\"defer connect\")\n"
        "\tRETURN AWAIT tcp::TcpStream::connect_asynchronous(\"localhost\", port)\n"
        "END FUNCTION connect_once\n"
        "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(10)\n"
        "\tRETURN 7\n"
        "END FUNCTION quick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tMUTABLE VALUE VARIABLE pending: ARRAY OF (Task OF (Result OF tcp::TcpStream AND string)) = ARRAY END\n"
        "\tpending.push(spawn_task(connect_once(port)))\n"
        "\tdetach_task(pending AT 0)\n"
        "\tprint(block_on_task(quick()))\n"
        "\tprint((pending AT 0).is_done())\n"
        "\tlistener.close()\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION main\n",
        "defer connect\n"
        "7\n"
        "true\n"
        "main done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    /* Cancel racing completion, in a loop: either outcome
       is clean, the stream closes, and nothing hangs. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "FROM std IMPORT tcp\n"
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION read_once(IMMUTABLE VALUE stream: tcp::TcpStream) RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tRETURN AWAIT stream.read_asynchronous(64)\n"
        "END FUNCTION read_once\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF (Result OF string AND string):\n"
        "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
        "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE writes: integer = 0\n"
        "\tWHILE i LESS THAN 50:\n"
        "\t\tIMMUTABLE VALUE VARIABLE client: tcp::TcpStream = AWAIT tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port) OTHERWISE ERROR\n"
        "\t\tIMMUTABLE VALUE VARIABLE accepted: tcp::TcpStream = AWAIT listener.accept_asynchronous() OTHERWISE ERROR\n"
        "\t\tIMMUTABLE VALUE VARIABLE pending: Task OF (Result OF string AND string) = spawn_task(read_once(client))\n"
        "\t\tBIND writes + accepted.write(\"x\").value_or(-1) TO writes\n"
        "\t\tIMMUTABLE VALUE VARIABLE cancelled: boolean = pending.cancel()\n"
        "\t\tdetach_task(pending)\n"
        "\t\tAWAIT asynchronous::sleep(1)\n"
        "\t\tclient.close()\n"
        "\t\taccepted.close()\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(writes)\n"
        "\tlistener.close()\n"
        "\tRETURN Success(\"done\")\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()).value_or(\"failed\"))\n"
        "END FUNCTION main\n",
        "50\ndone\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 15000);
}
