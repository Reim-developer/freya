#include "../test_util.h"
#include "http_server.h"
#include "unity.h"
#include "vm/internal.h"

/* Regression: async HTTPS drives libcurl's multi handle
   through the reactor (socket interest as uv_poll, one
   uv_timer for libcurl's timeout and the Freya policy
   deadlines) instead of queueing the whole transfer on
   the libuv threadpool. The phases pin the consequences
   by counts and events, never by elapsed time:
   FreyaVmStats counts threadpool work queued and the
   most HTTPS transfers active at once, so a fetch that
   queued on the pool or transfers that serialized in
   pool-size batches change a count on any machine,
   however loaded. A file write lands while pool-size
   transfers are held open and every one is still
   cancellable afterwards; a fetch lands while every
   pool thread is saturated by FIFO file writes, and
   only its landing releases the FIFO readers;
   concurrent transfers beyond the pool size are all
   active at once; cancelling mid-transfer closes the
   socket the server is holding, so the next fetch is
   served; a stalled body fails on the read inactivity
   deadline while a slow drip inside it succeeds (the
   one inherently timed phase: the assertion is the
   outcome against a server that never releases the
   stall, with drip gaps an eighth of the deadline and
   a total drip longer than it, inside a bound far below
   the connect timeout a lost readiness event would wait
   out); sequential fetches on one VM each land, so a
   socket value reused after its predecessor closed never
   inherits the predecessor's poll watcher; a refused
   connection fails as itself, distinct from every
   timeout; a redirect loop
   exhausts the budget with the established text; and
   dropping a spawned transfer the server is holding
   open, with no deadline to wait out, closes its
   socket and leaves the next VM able to fetch. Before
   the multi drive, the held transfers occupied the
   pool, the concurrent transfers serialized in
   pool-size batches, and a cancelled transfer kept its
   socket until its timeout. */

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
   then holds the socket, /drip sends one byte every 125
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
    /* Created once the partial body is on the wire, so
       the program cancels a transfer the server is
       provably holding instead of sleeping and hoping. */
    const char *partial_flag;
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
                "HTTP/1.1 200 OK\r\nContent-Length: 12\r\n"
                "Connection: close\r\n\r\n";
            const char *letters = "abcdefghijkl";
            int byte;
            regression_send_all(client, head, strlen(head));
            for (byte = 0; byte < 12; byte++) {
                drip_sleep_ms(125);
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
            if (server->partial_flag != NULL) {
                FILE *flag = fopen(server->partial_flag, "wb");
                if (flag != NULL) {
                    fputs("partial", flag);
                    fclose(flag);
                }
            }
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
                             int connections,
                             const char *partial_flag) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    memset(server, 0, sizeof *server);
    server->connections = connections;
    server->partial_flag = partial_flag;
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
    "FROM std IMPORT https\n"                              \
    "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n" \
    "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE port: integer, IMMUTABLE VALUE path: string, "        \
    "IMMUTABLE VALUE read_ms: integer, IMMUTABLE VALUE total_ms: integer) RETURNS IMMUTABLE VALUE Future OF string:\n"         \
    "\tIMMUTABLE VALUE VARIABLE result: Result OF string AND string = AWAIT "                \
    "https::request_asynchronous(\"GET\", "                                     \
    "\"http://127.0.0.1:{port}\" + path, ARRAY END, EMPTY STRING, 0, FALSE, "           \
    "EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, read_ms, total_ms, \"auto\", "     \
    "EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END)\n"                                     \
    "\tMATCH result:\n"                                                 \
    "\t\tCASE Success(IMMUTABLE VALUE body):\n"                                         \
    "\t\t\tRETURN body\n"                                               \
    "\t\tEND\n"                                                         \
    "\t\tCASE Failure(IMMUTABLE VALUE message):\n"                                      \
    "\t\t\tRETURN message\n"                                            \
    "\t\tEND\n"                                                         \
    "\tEND\n"                                                           \
    "END FUNCTION fetch\n"

/* expect_output that also returns the run, so phases can
   assert the instrumentation counts. */
static RunResult expect_output_stats(const char *source,
                                     const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    return result;
}

/* Scheduler turns, not time: spawned frames are queued
   ahead of the first yield, their primitives are queued
   ahead of the woken caller, so a few yields guarantee
   every spawned operation has started (transfer added
   to the multi handle, file work queued) before the
   caller proceeds, on any machine. Eight turns is
   margin over the two the queue order needs. */
#define SETTLE_SOURCE                                                   \
    "FROM std IMPORT asynchronous\n"              \
    "PRIVATE ASYNCHRONOUS FUNCTION settle() RETURNS IMMUTABLE VALUE Future OF void:\n"  \
    "\tMUTABLE VALUE VARIABLE turn: integer = 0\n"                           \
    "\tWHILE turn LESS THAN 8:\n"                                      \
    "\t\tAWAIT asynchronous::yield_now()\n"                           \
    "\t\tBIND turn + 1 TO turn\n"                                     \
    "\tEND\n"                                                          \
    "END FUNCTION settle\n"

void test_regression_156_curl_multi_reactor(void) {
    RegressionHoldListener hold;
    int pool = pool_size_for_test();
    char source[16384];
    char message[160];
    RunResult result;

    TEST_ASSERT_TRUE(regression_hold_listener_start(&hold));
    remove("freya-regression-156-write.txt");

    if (pool <= 64) {
        /* Pool independence, held transfers: pool-size
           fetches to a listener that never answers stay
           in flight, a file write lands while they are
           held, and every held fetch is still cancellable
           afterwards. The counts pin the mechanism: all
           pool transfers active at once, and exactly one
           threadpool work item queued (the write), so no
           fetch ever queued on the pool. On the
           threadpool drive the queued count includes the
           fetches, the write lands only after their total
           timeout (the safety bound that lets this phase
           end at all on that drive), and the cancels find
           them already done. */
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            SETTLE_SOURCE
            "FROM std IMPORT fs\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer, IMMUTABLE VALUE blockers: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF string) = ARRAY END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN blockers:\n"
            "\t\ttasks.push(spawn_task(fetch(port, \"/hold\", 0, 10000)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tAWAIT settle()\n"
            "\tIMMUTABLE VALUE VARIABLE written: Result OF integer AND string = AWAIT fs::write_asynchronous(\"freya-regression-156-write.txt\", \"landed\")\n"
            "\tprint(written.value_or(0))\n"
            "\tMUTABLE VALUE VARIABLE cancels: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF string IN tasks:\n"
            "\t\tIF task.cancel():\n"
            "\t\t\tBIND cancels + 1 TO cancels\n"
            "\t\tEND\n"
            "\t\tdetach_task(task)\n"
            "\tEND\n"
            "\tprint(cancels)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d, %d))\n"
            "END FUNCTION main\n",
            hold.port, pool);
        {
            char expected[128];
            snprintf(expected, sizeof expected, "6\n%d\n",
                     pool);
            result = expect_output_stats(source, expected);
        }
        snprintf(message, sizeof message,
                 "held transfers were not all active at "
                 "once: max %zu of %d",
                 result.stats.https_max_active_transfers,
                 pool);
        TEST_ASSERT_TRUE_MESSAGE(
            result.stats.https_max_active_transfers ==
                (size_t)pool,
            message);
        snprintf(message, sizeof message,
                 "a held fetch queued on the threadpool: "
                 "%zu work items queued, want 1 (the write)",
                 result.stats.threadpool_work_queued);
        TEST_ASSERT_TRUE_MESSAGE(
            result.stats.threadpool_work_queued == 1,
            message);
        remove("freya-regression-156-write.txt");
    }

#if !defined(_WIN32)
    if (pool <= 64) {
        /* Pool independence, saturated pool: every pool
           thread blocked in a FIFO write, a fetch still
           lands, and only the landed fetch releases the
           FIFO readers (the program writes the release
           flag synchronously after the fetch, so the
           writers cannot complete before it). The counts
           pin the mechanism: exactly pool work items
           queued (the FIFO writes), so the fetch never
           queued behind them. On the threadpool drive
           the fetch queues behind the writes, the queued
           count is pool plus one, and the readers'
           safety bound is what eventually releases the
           writers so the phase ends and the count
           assertion can fail. */
        RegressionServer server;
        RegressionFifoBlockers fifos;
        const char *responses[1];
        responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
            "Connection: close\r\n\r\nok";
        TEST_ASSERT_TRUE(
            regression_server_start(&server, 1, responses));
        remove("freya-regression-156-release.txt");
        TEST_ASSERT_TRUE(regression_fifo_blockers_start_gated(
            &fifos, "156", pool,
            "freya-regression-156-release.txt", 30000));
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            SETTLE_SOURCE
            "FROM std IMPORT fs\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fifo_writer(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Future OF boolean:\n"
            "\tIMMUTABLE VALUE VARIABLE result: Result OF integer AND string = AWAIT fs::write_asynchronous(\"freya-regression-fifo-156-{n}\", \"fifo\")\n"
            "\tRETURN result.is_success()\n"
            "END FUNCTION fifo_writer\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer, IMMUTABLE VALUE blockers: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF boolean) = ARRAY END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN blockers:\n"
            "\t\ttasks.push(spawn_task(fifo_writer(i)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tAWAIT settle()\n"
            "\tprint(AWAIT fetch(port, \"/ok\", 0, 0))\n"
            "\tIMMUTABLE VALUE VARIABLE released: Result OF integer AND string = fs::write(\"freya-regression-156-release.txt\", \"go\")\n"
            "\tprint(released.value_or(0))\n"
            "\tMUTABLE VALUE VARIABLE successes: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF boolean IN tasks:\n"
            "\t\tIF AWAIT task:\n"
            "\t\t\tBIND successes + 1 TO successes\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tprint(successes)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d, %d))\n"
            "END FUNCTION main\n",
            server.port, pool);
        {
            char expected[128];
            snprintf(expected, sizeof expected,
                     "ok\n2\n%d\n", pool);
            result = expect_output_stats(source, expected);
        }
        snprintf(message, sizeof message,
                 "the fetch queued on the saturated "
                 "threadpool: %zu work items queued, want "
                 "%d (the FIFO writes)",
                 result.stats.threadpool_work_queued, pool);
        TEST_ASSERT_TRUE_MESSAGE(
            result.stats.threadpool_work_queued ==
                (size_t)pool,
            message);
        TEST_ASSERT_TRUE(
            result.stats.https_max_active_transfers == 1);
        regression_fifo_blockers_join(&fifos);
        regression_server_join(&server);
        remove("freya-regression-156-release.txt");
    }
#endif

    {
        /* Concurrent transfers beyond the pool size: all
           of them are active on the multi handle at once,
           instead of serializing in pool-size batches.
           The count is the proof: the maximum active
           transfers equals the spawned count, which a
           pool-capped drive cannot reach however fast it
           runs, and no transfer queued on the pool. The
           transfers carry no deadline and the listener
           never answers, so every one is still
           cancellable after the settle turns, and every
           cancellation completes within the next settle. */
        int count = pool + 8;
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            SETTLE_SOURCE
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer, IMMUTABLE VALUE count: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF string) = ARRAY END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN count:\n"
            "\t\ttasks.push(spawn_task(fetch(port, \"/hold\", 0, 0)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tAWAIT settle()\n"
            "\tMUTABLE VALUE VARIABLE cancels: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF string IN tasks:\n"
            "\t\tIF task.cancel():\n"
            "\t\t\tBIND cancels + 1 TO cancels\n"
            "\t\tEND\n"
            "\t\tdetach_task(task)\n"
            "\tEND\n"
            "\tprint(cancels)\n"
            "\tAWAIT settle()\n"
            "\tMUTABLE VALUE VARIABLE dones: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF string IN tasks:\n"
            "\t\tIF task.is_done():\n"
            "\t\t\tBIND dones + 1 TO dones\n"
            "\t\tEND\n"
            "\t\tdetach_task(task)\n"
            "\tEND\n"
            "\tprint(dones)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d, %d))\n"
            "END FUNCTION main\n",
            hold.port, count);
        {
            char expected[64];
            snprintf(expected, sizeof expected, "%d\n%d\n",
                     count, count);
            result = expect_output_stats(source, expected);
        }
        snprintf(message, sizeof message,
                 "transfers serialized below the spawned "
                 "count: max %zu active of %d spawned "
                 "(pool %d)",
                 result.stats.https_max_active_transfers,
                 count, pool);
        TEST_ASSERT_TRUE_MESSAGE(
            result.stats.https_max_active_transfers ==
                (size_t)count,
            message);
        snprintf(message, sizeof message,
                 "a concurrent fetch queued on the "
                 "threadpool: %zu work items queued",
                 result.stats.threadpool_work_queued);
        TEST_ASSERT_TRUE_MESSAGE(
            result.stats.threadpool_work_queued == 0,
            message);
    }

    {
        /* Cancellation mid-transfer, read deadline, and
           slow drip on one scripted server: the stalled
           body fails on read inactivity against a server
           that never releases it, the drip inside the
           deadline succeeds byte by byte over a total
           longer than the deadline (gaps of 125 ms
           against a 1000 ms deadline, an eightfold margin
           for scheduler delay on either side), and the
           cancelled partial transfer closes its socket so
           the server serves the next fetch. The program
           waits for the server's partial-body flag, an
           event, before cancelling, and waits for the
           task to report done, a condition, after it.
           The server accepted every request, and the
           whole phase lands far inside the 30 second
           connect timeout: a readiness event lost to a
           reused socket value (the Windows flake this
           phase caught, where the drip failed as "connect
           timeout exceeded") waits that timeout out and
           breaks both the output and the bound. */
        DripServer drip;
        int64_t phase_started_ms = regression_now_ms();
        remove("freya-regression-156-partial.txt");
        TEST_ASSERT_TRUE(drip_server_start(
            &drip, 4, "freya-regression-156-partial.txt"));
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "FROM std IMPORT asynchronous\n"
            "FROM std IMPORT fs\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tprint(AWAIT fetch(port, \"/stall\", 1000, 0))\n"
            "\tprint(AWAIT fetch(port, \"/drip\", 1000, 0))\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF string = spawn_task(fetch(port, \"/partial\", 0, 0))\n"
            "\tWHILE NOT fs::exists(\"freya-regression-156-partial.txt\"):\n"
            "\t\tIF task.is_done():\n"
            "\t\t\tBREAK\n"
            "\t\tEND\n"
            "\t\tAWAIT asynchronous::sleep(5)\n"
            "\tEND\n"
            "\tprint(task.cancel())\n"
            "\tWHILE NOT task.is_done():\n"
            "\t\tAWAIT asynchronous::sleep(5)\n"
            "\tEND\n"
            "\tprint(task.is_done())\n"
            "\tdetach_task(task)\n"
            "\tprint(AWAIT fetch(port, \"/ok\", 0, 0))\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d))\n"
            "END FUNCTION main\n",
            drip.port);
        result = expect_output_stats(source,
                                     "read timeout exceeded\n"
                                     "abcdefghijkl\n"
                                     "true\n"
                                     "true\n"
                                     "ok\n");
        TEST_ASSERT_TRUE(
            result.stats.threadpool_work_queued == 0);
        snprintf(message, sizeof message,
                 "stall and drip phase took %lld ms, past "
                 "the bound a lost readiness event breaks",
                 (long long)(regression_now_ms() -
                             phase_started_ms));
        TEST_ASSERT_TRUE_MESSAGE(
            regression_now_ms() - phase_started_ms < 20000,
            message);
        drip_server_join(&drip);
        TEST_ASSERT_TRUE(drip.accepted == 4);
        TEST_ASSERT_TRUE(drip.partial_closed);
        remove("freya-regression-156-partial.txt");
    }

    {
        /* Sequential fetches on one VM: every response
           closes its connection, so each fetch opens a
           fresh socket that may reuse its predecessor's
           value. Every one lands: a poll entry cached
           across the close would watch the dead socket on
           Windows and the fetch would wait out the connect
           timeout instead of readiness. Sixteen rounds
           make value reuse the common case, and the bound
           is far below one connect timeout. */
        DripServer drip;
        int64_t phase_started_ms = regression_now_ms();
        char expected[64];
        int i;
        TEST_ASSERT_TRUE(
            drip_server_start(&drip, 16, NULL));
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 16:\n"
            "\t\tprint(AWAIT fetch(port, \"/ok\", 5000, 0))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d))\n"
            "END FUNCTION main\n",
            drip.port);
        expected[0] = '\0';
        for (i = 0; i < 16; i++) {
            strcat(expected, "ok\n");
        }
        result = expect_output_stats(source, expected);
        TEST_ASSERT_TRUE(
            result.stats.threadpool_work_queued == 0);
        snprintf(message, sizeof message,
                 "sequential fetches took %lld ms, past "
                 "the bound a lost readiness event breaks",
                 (long long)(regression_now_ms() -
                             phase_started_ms));
        TEST_ASSERT_TRUE_MESSAGE(
            regression_now_ms() - phase_started_ms < 20000,
            message);
        drip_server_join(&drip);
        TEST_ASSERT_TRUE(drip.accepted == 16);
    }

    {
        /* Connection refused is its own outcome, distinct
           from every timeout class: a port bound and
           released before the fetch refuses at once, and
           the failure names the connect failure, never a
           deadline. */
        RegressionSocket probe;
        struct sockaddr_in address;
        socklen_t address_length = sizeof address;
        int refused_port;
        char expected[96];
#if defined(_WIN32)
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#endif
        probe = socket(AF_INET, SOCK_STREAM, 0);
        TEST_ASSERT_TRUE(probe != REGRESSION_INVALID_SOCKET);
        memset(&address, 0, sizeof address);
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(0x7f000001u);
        address.sin_port = 0;
        TEST_ASSERT_TRUE(
            bind(probe, (struct sockaddr *)&address,
                 sizeof address) == 0);
        TEST_ASSERT_TRUE(
            getsockname(probe, (struct sockaddr *)&address,
                        &address_length) == 0);
        refused_port = (int)ntohs(address.sin_port);
        regression_close(probe);
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(fetch(%d, \"/ok\", 1000, 0)))\n"
            "END FUNCTION main\n",
            refused_port);
        snprintf(expected, sizeof expected,
                 "cannot connect to 127.0.0.1:%d\n",
                 refused_port);
        expect_output(source, expected);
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
            "FROM std::asynchronous IMPORT block_on_task\n"
            "FROM std IMPORT https\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF string:\n"
            "\tIMMUTABLE VALUE VARIABLE result: Result OF string AND string = AWAIT https::request_asynchronous(\"GET\", \"http://127.0.0.1:{port}/loop\", ARRAY END, EMPTY STRING, 3, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END)\n"
            "\tMATCH result:\n"
            "\t\tCASE Success(IMMUTABLE VALUE body):\n"
            "\t\t\tRETURN body\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tRETURN message\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION fetch\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(fetch(%d)))\n"
            "END FUNCTION main\n",
            server.port);
        result = expect_output_stats(
            source, "too many redirects (max 3)\n");
        TEST_ASSERT_TRUE(
            result.stats.https_max_active_transfers == 1);
        TEST_ASSERT_TRUE(
            result.stats.threadpool_work_queued == 0);
        regression_server_join(&server);
    }

    {
        /* Drop and destroy with a transfer in flight: the
           server sends a partial body and holds the
           socket, the program waits for that event, then
           main returns while the fetch is still held
           open. The transfer carries no deadline and the
           server never completes it, so returning at all
           proves the outermost block_on_task drop and VM
           destroy remove the handle instead of waiting
           for the transfer; the server observing its
           socket close is the event proof, and the next
           VM fetches normally on the same server. */
        DripServer drip;
        remove("freya-regression-156-partial.txt");
        TEST_ASSERT_TRUE(drip_server_start(
            &drip, 2, "freya-regression-156-partial.txt"));
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "FROM std IMPORT asynchronous\n"
            "FROM std IMPORT fs\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tIMMUTABLE VALUE VARIABLE held: Task OF string = spawn_task(fetch(port, \"/partial\", 0, 0))\n"
            "\tWHILE NOT fs::exists(\"freya-regression-156-partial.txt\"):\n"
            "\t\tIF held.is_done():\n"
            "\t\t\tBREAK\n"
            "\t\tEND\n"
            "\t\tAWAIT asynchronous::sleep(5)\n"
            "\tEND\n"
            "\tdetach_task(held)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d))\n"
            "\tprint(\"main done\")\n"
            "END FUNCTION main\n",
            drip.port);
        result = expect_output_stats(source, "main done\n");
        TEST_ASSERT_TRUE(
            result.stats.https_max_active_transfers == 1);
        TEST_ASSERT_TRUE(
            result.stats.threadpool_work_queued == 0);
        snprintf(
            source, sizeof source,
            FETCH_SOURCE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(fetch(%d, \"/ok\", 0, 0)))\n"
            "END FUNCTION main\n",
            drip.port);
        expect_output(source, "ok\n");
        drip_server_join(&drip);
        TEST_ASSERT_TRUE(drip.partial_closed);
        remove("freya-regression-156-partial.txt");
    }

    regression_close(hold.listener);
}
