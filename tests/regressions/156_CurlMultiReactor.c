#include "../test_util.h"
#include "http_server.h"
#include "unity.h"
#include "vm/internal.h"

#include <time.h>

/* Regression: async HTTPS drives libcurl's multi handle
   through the reactor (socket interest as uv_poll, one
   uv_timer for libcurl's timeout and the Freya policy
   deadlines) instead of queueing the whole transfer on
   the libuv threadpool. The phases pin the consequences:
   a file write lands while pool-size transfers are held
   open, and a fetch lands while every pool thread is
   saturated by FIFO file writes, so HTTPS neither
   consumes nor waits for the pool; concurrent transfers
   beyond the pool size all run at once; cancelling
   mid-transfer closes the socket the server is holding,
   so the next fetch is served at once; a stalled body
   fails on the read inactivity deadline while a slow
   drip inside it succeeds; a redirect loop exhausts the
   budget with the established text; and VM destroy with
   a transfer in flight returns promptly and leaves the
   next VM able to fetch. Before the multi drive, the
   held transfers occupied the pool, the concurrent
   transfers serialized in pool-size batches, and a
   cancelled transfer kept its socket until its timeout. */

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

static int pool_size_for_test(void) {
    const char *value = getenv("UV_THREADPOOL_SIZE");
    if (value == NULL ||
        !freya_vm_threadpool_size_valid(value)) {
        return 4;
    }
    return atoi(value);
}

/* Scripted drip server: /stall sends a partial body and
   then holds the socket, /drip sends one byte every 150
   ms, /partial sends a partial body and records whether
   the client closes the socket (real cancellation), and
   every other path answers "ok". One thread serves the
   connections in order; the test joins it. */
typedef struct {
    RegressionSocket listener;
    int port;
    int connections;
    volatile int done;
    volatile int accepted;
    volatile int partial_closed;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} DripServer;

static void drip_sleep_ms(int64_t ms) {
    sleep_ms(ms);
}

#if defined(_WIN32)
static DWORD WINAPI drip_server_main(LPVOID argument)
#else
static void *drip_server_main(void *argument)
#endif
{
    DripServer *server = (DripServer *)argument;
    int i;
    for (i = 0; i < server->connections; i++) {
        RegressionSocket client;
        char request[8192];
        size_t used;
        fd_set readable;
        struct timeval timeout;
        int ready;
        FD_ZERO(&readable);
        FD_SET(server->listener, &readable);
        timeout.tv_sec = REGRESSION_ACCEPT_TIMEOUT_MS / 1000;
        timeout.tv_usec = 0;
#if defined(_WIN32)
        ready = select(0, &readable, NULL, NULL, &timeout);
#else
        ready = select(server->listener + 1, &readable, NULL,
                       NULL, &timeout);
#endif
        if (ready <= 0) {
            break;
        }
        client = accept(server->listener, NULL, NULL);
        if (client == REGRESSION_INVALID_SOCKET) {
            break;
        }
        server->accepted = i + 1;
        regression_set_timeouts(client,
                                REGRESSION_IO_TIMEOUT_MS);
        used = regression_read_request(client, request,
                                       sizeof request);
        request[used < sizeof request ? used
                                      : sizeof request - 1] =
            '\0';
        if (strstr(request, " /stall ") != NULL) {
            const char *head =
                "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
                "Connection: close\r\n\r\n0123";
            char buffer[64];
            regression_send_all(client, head, strlen(head));
            /* Hold until the client read deadline closes
               the socket, bounded so the suite never
               hangs on a client that keeps waiting. */
            regression_set_timeouts(client, 5000);
            (void)recv(client, buffer, sizeof buffer, 0);
        } else if (strstr(request, " /drip ") != NULL) {
            const char *head =
                "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
                "Connection: close\r\n\r\n";
            const char *letters = "abcde";
            int byte;
            regression_send_all(client, head, strlen(head));
            for (byte = 0; byte < 5; byte++) {
                drip_sleep_ms(150);
                if (!regression_send_all(
                        client, letters + byte, 1)) {
                    break;
                }
            }
        } else if (strstr(request, " /partial ") != NULL) {
            const char *head =
                "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
                "Connection: close\r\n\r\n0123";
            char buffer[64];
            int got;
            regression_send_all(client, head, strlen(head));
            regression_set_timeouts(client, 5000);
            got = (int)recv(client, buffer, sizeof buffer, 0);
            if (got <= 0) {
                server->partial_closed = 1;
            }
        } else {
            const char *ok =
                "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
                "Connection: close\r\n\r\nok";
            regression_send_all(client, ok, strlen(ok));
        }
        regression_close(client);
    }
    regression_close(server->listener);
    server->done = 1;
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int drip_server_start(DripServer *server,
                             int connections) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(server, 0, sizeof *server);
    server->connections = connections;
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
        listen(server->listener, 128) != 0 ||
        getsockname(server->listener,
                    (struct sockaddr *)&address,
                    &address_length) != 0) {
        regression_close(server->listener);
        return 0;
    }
    server->port = (int)ntohs(address.sin_port);
#if defined(_WIN32)
    server->thread =
        CreateThread(NULL, 0, drip_server_main, server, 0,
                     NULL);
    return server->thread != NULL;
#else
    return pthread_create(&server->thread, NULL,
                          drip_server_main, server) == 0;
#endif
}

static void drip_server_join(DripServer *server) {
    int64_t deadline =
        regression_now_ms() + REGRESSION_JOIN_TIMEOUT_MS;
    while (!server->done) {
        if (regression_now_ms() >= deadline) {
            fprintf(stderr,
                    "drip server on port %d did not finish "
                    "(accepted %d of %d connections)\n",
                    server->port, server->accepted,
                    server->connections);
            fflush(stderr);
            _Exit(1);
        }
        sleep_ms(5);
    }
#if defined(_WIN32)
    WaitForSingleObject(server->thread, INFINITE);
    CloseHandle(server->thread);
#else
    pthread_join(server->thread, NULL);
#endif
}

#define FETCH_SOURCE                                                    \
    "IMPORT std::https FROM std AS https\n"                              \
    "PRIVATE ASYNCHRONOUS FUNCTION fetch(port: integer, path: string, "        \
    "read_ms: integer, total_ms: integer) RETURNS Future OF string:\n"         \
    "\tVARIABLE result: Result OF string AND string = AWAIT "                \
    "https::request_asynchronous(\"GET\", "                                     \
    "\"http://127.0.0.1:{port}\" + path, ARRAY END, EMPTY STRING, 0, FALSE, "           \
    "EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, read_ms, total_ms, \"auto\", "     \
    "EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END)\n"                                     \
    "\tMATCH result:\n"                                                 \
    "\t\tCASE Success(body):\n"                                         \
    "\t\t\tRETURN body\n"                                               \
    "\t\tEND\n"                                                         \
    "\t\tCASE Failure(message):\n"                                      \
    "\t\t\tRETURN message\n"                                            \
    "\t\tEND\n"                                                         \
    "\tEND\n"                                                           \
    "END FUNCTION fetch\n"

void test_regression_156_curl_multi_reactor(void) {
    RegressionHoldListener hold;
    int pool = pool_size_for_test();
    char source[16384];
    struct timespec start;

    TEST_ASSERT_TRUE(regression_hold_listener_start(&hold));
    remove("freya-regression-156-write.txt");

    if (pool <= 64) {
        /* Pool independence, held transfers: pool-size
           fetches to a listener that never answers stay
           in flight, a file write lands at once, and the
           held fetches then cancel for real. On the
           threadpool drive the write queued behind the
           fetches until their total timeout and the
           cancels found them already done. */
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "IMPORT std::asynchronous FROM std AS asynchronous\n"
            "IMPORT std::fs FROM std AS fs\n"
            "IMPORT std::time FROM std AS time\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(port: integer, blockers: integer) RETURNS Future OF void:\n"
            "\tMUTABLE VARIABLE tasks: ARRAY OF (Task OF string) = ARRAY END\n"
            "\tMUTABLE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN blockers:\n"
            "\t\ttasks.push(spawn(fetch(port, \"/hold\", 0, 10000)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tAWAIT asynchronous::sleep(200)\n"
            "\tVARIABLE began: float = time::now()\n"
            "\tVARIABLE written: Result OF integer AND string = AWAIT fs::write_asynchronous(\"freya-regression-156-write.txt\", \"landed\")\n"
            "\tprint(written.value_or(0))\n"
            "\tprint(time::elapsed_ms(began) LESS THAN 1000)\n"
            "\tMUTABLE VARIABLE cancels: integer = 0\n"
            "\tFOR task: Task OF string IN tasks:\n"
            "\t\tIF task.cancel():\n"
            "\t\t\tBIND cancels + 1 TO cancels\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tprint(cancels)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tblock_on(run(%d, %d))\n"
            "END FUNCTION main\n",
            hold.port, pool);
        timespec_get(&start, TIME_UTC);
        {
            char expected[128];
            snprintf(expected, sizeof expected,
                     "6\ntrue\n%d\n", pool);
            expect_output(source, expected);
        }
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 5000);
        remove("freya-regression-156-write.txt");
    }

#if !defined(_WIN32)
    if (pool <= 64) {
        /* Pool independence, saturated pool: every pool
           thread blocked in a FIFO write, a fetch still
           lands at once. On the threadpool drive the
           fetch queued behind the writes until a reader
           released them. */
        RegressionServer server;
        RegressionFifoBlockers fifos;
        const char *responses[1];
        responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
            "Connection: close\r\n\r\nok";
        TEST_ASSERT_TRUE(
            regression_server_start(&server, 1, responses));
        TEST_ASSERT_TRUE(regression_fifo_blockers_start(
            &fifos, "156", pool, 2500));
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "IMPORT std::asynchronous FROM std AS asynchronous\n"
            "IMPORT std::fs FROM std AS fs\n"
            "IMPORT std::time FROM std AS time\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fifo_writer(n: integer) RETURNS Future OF boolean:\n"
            "\tVARIABLE result: Result OF integer AND string = AWAIT fs::write_asynchronous(\"freya-regression-fifo-156-{n}\", \"fifo\")\n"
            "\tRETURN result.is_success()\n"
            "END FUNCTION fifo_writer\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(port: integer, blockers: integer) RETURNS Future OF void:\n"
            "\tMUTABLE VARIABLE tasks: ARRAY OF (Task OF boolean) = ARRAY END\n"
            "\tMUTABLE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN blockers:\n"
            "\t\ttasks.push(spawn(fifo_writer(i)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tAWAIT asynchronous::sleep(200)\n"
            "\tVARIABLE began: float = time::now()\n"
            "\tprint(AWAIT fetch(port, \"/ok\", 0, 0))\n"
            "\tprint(time::elapsed_ms(began) LESS THAN 1000)\n"
            "\tMUTABLE VARIABLE successes: integer = 0\n"
            "\tFOR task: Task OF boolean IN tasks:\n"
            "\t\tIF AWAIT task:\n"
            "\t\t\tBIND successes + 1 TO successes\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tprint(successes)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tblock_on(run(%d, %d))\n"
            "END FUNCTION main\n",
            server.port, pool);
        {
            char expected[128];
            snprintf(expected, sizeof expected,
                     "ok\ntrue\n%d\n", pool);
            expect_output(source, expected);
        }
        regression_fifo_blockers_join(&fifos);
        regression_server_join(&server);
    }
#endif

    {
        /* Concurrent transfers beyond the pool size: all
           of them wait on the multi handle at once and
           hit the same total deadline together, instead
           of serializing in pool-size batches. The
           pending transfers are also the deadlock
           readiness source: block_on parks, never
           reports a deadlock. The elapsed budget is
           measured inside the program, around the spawn
           and await only: a C-side budget also pays for
           compiling the source and creating the VM, which
           on a slow runner can exceed the slack by itself
           (the Windows ARM64 job failed this phase at a
           1600 ms C-side bound while every transfer still
           hit its deadline). One shared 700 ms deadline lands
           well under 1400 ms; even the smallest
           serialization, two pool-size batches, needs
           over 1400 ms, so the bound keeps its teeth at
           every pool size. */
        int count = pool + 8;
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "IMPORT std::time FROM std AS time\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(port: integer, count: integer) RETURNS Future OF void:\n"
            "\tVARIABLE began: float = time::now()\n"
            "\tMUTABLE VARIABLE tasks: ARRAY OF (Task OF string) = ARRAY END\n"
            "\tMUTABLE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN count:\n"
            "\t\ttasks.push(spawn(fetch(port, \"/hold\", 0, 700)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tMUTABLE VARIABLE timeouts: integer = 0\n"
            "\tFOR task: Task OF string IN tasks:\n"
            "\t\tIF AWAIT task EQUAL \"total timeout exceeded\":\n"
            "\t\t\tBIND timeouts + 1 TO timeouts\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tprint(timeouts)\n"
            "\tprint(time::elapsed_ms(began) LESS THAN 1400)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tblock_on(run(%d, %d))\n"
            "END FUNCTION main\n",
            hold.port, count);
        timespec_get(&start, TIME_UTC);
        {
            char expected[64];
            snprintf(expected, sizeof expected,
                     "%d\ntrue\n", count);
            expect_output(source, expected);
        }
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
    }

    {
        /* Cancellation mid-transfer, read deadline, and
           slow drip on one scripted server: the stalled
           body fails on read inactivity, the drip inside
           the deadline succeeds byte by byte, and the
           cancelled partial transfer closes its socket
           so the server serves the next fetch at once. */
        DripServer drip;
        TEST_ASSERT_TRUE(drip_server_start(&drip, 4));
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "IMPORT std::asynchronous FROM std AS asynchronous\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(port: integer) RETURNS Future OF void:\n"
            "\tprint(AWAIT fetch(port, \"/stall\", 400, 0))\n"
            "\tprint(AWAIT fetch(port, \"/drip\", 400, 0))\n"
            "\tVARIABLE task: Task OF string = spawn(fetch(port, \"/partial\", 0, 10000))\n"
            "\tAWAIT asynchronous::sleep(300)\n"
            "\tprint(task.cancel())\n"
            "\tAWAIT asynchronous::sleep(100)\n"
            "\tprint(task.is_done())\n"
            "\tprint(AWAIT fetch(port, \"/ok\", 0, 0))\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tblock_on(run(%d))\n"
            "END FUNCTION main\n",
            drip.port);
        timespec_get(&start, TIME_UTC);
        expect_output(source,
                      "read timeout exceeded\n"
                      "abcde\n"
                      "true\n"
                      "true\n"
                      "ok\n");
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 6000);
        drip_server_join(&drip);
        TEST_ASSERT_TRUE(drip.partial_closed);
    }

    {
        /* Redirect loop: the budget exhausts with the
           established text on the async drive, exactly
           as on the synchronous one. */
        RegressionServer server;
        const char *responses[4];
        int i;
        for (i = 0; i < 4; i++) {
            responses[i] =
                "HTTP/1.1 302 Found\r\nLocation: /loop\r\n"
                "Content-Length: 0\r\n"
                "Connection: close\r\n\r\n";
        }
        TEST_ASSERT_TRUE(
            regression_server_start(&server, 4, responses));
        snprintf(
            source, sizeof source,
            "IMPORT std::https FROM std AS https\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fetch(port: integer) RETURNS Future OF string:\n"
            "\tVARIABLE result: Result OF string AND string = AWAIT https::request_asynchronous(\"GET\", \"http://127.0.0.1:{port}/loop\", ARRAY END, EMPTY STRING, 3, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END)\n"
            "\tMATCH result:\n"
            "\t\tCASE Success(body):\n"
            "\t\t\tRETURN body\n"
            "\t\tEND\n"
            "\t\tCASE Failure(message):\n"
            "\t\t\tRETURN message\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION fetch\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(block_on(fetch(%d)))\n"
            "END FUNCTION main\n",
            server.port);
        expect_output(source, "too many redirects (max 3)\n");
        regression_server_join(&server);
    }

    {
        /* Destroy with a transfer in flight: main returns
           while the fetch is held open, destroy removes
           the handle instead of waiting out the total
           timeout, and the next VM fetches normally. The
           C-side budget includes compiling the source, so
           it sits at half the 10000 ms total timeout:
           prompt destroy passes on a slow runner, waiting
           the timeout out does not. */
        RegressionServer server;
        const char *responses[1];
        responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
            "Connection: close\r\n\r\nok";
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "IMPORT std::asynchronous FROM std AS asynchronous\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(port: integer) RETURNS Future OF void:\n"
            "\tVARIABLE held: Task OF string = spawn(fetch(port, \"/hold\", 0, 10000))\n"
            "\tAWAIT asynchronous::sleep(200)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tblock_on(run(%d))\n"
            "\tprint(\"main done\")\n"
            "END FUNCTION main\n",
            hold.port);
        timespec_get(&start, TIME_UTC);
        expect_output(source, "main done\n");
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 5000);
        TEST_ASSERT_TRUE(
            regression_server_start(&server, 1, responses));
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(block_on(fetch(%d, \"/ok\", 0, 0)))\n"
            "END FUNCTION main\n",
            server.port);
        expect_output(source, "ok\n");
        regression_server_join(&server);
    }

    regression_close(hold.listener);
}
