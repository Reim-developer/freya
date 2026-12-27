#include "../test_util.h"
#include "http_server.h"
#include "unity.h"
#include "vm/internal.h"

#include <time.h>

/* Regression: async file and HTTP work queues on the
   libuv threadpool instead of spawning a thread per
   operation. The pool is process-global, sized by
   UV_THREADPOOL_SIZE (default 4, read once at pool
   initialization), and Freya validates that variable
   before the first queue: libuv's own atoi parsing would
   turn 0 and non-numeric text into 1 and wrap a negative
   value to the 1024 maximum, so every value outside
   decimal digits forming 1 to 1024 is invalid here. The
   validator is exercised directly because the pool
   initializes once per process and this suite has already
   queued work; the invalid-value operation failure is
   exercised through the real binary in the e2e suite,
   where each child process starts with a fresh pool.
   Saturation uses HTTP requests to a listener that never
   answers, occupying every pool thread until their total
   timeout: a write queued behind them and then cancelled
   must never run, a running request cancelled must
   complete its future at once and discard its result,
   concurrent file and HTTP work beyond the pool size must
   all complete, and VM destroy with queued and running
   work must return promptly, drop the queued write, and
   leave the pool usable for the next VM. */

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

/* A listener that never accepts: connections complete in
   the kernel backlog, requests are sent, and no response
   ever arrives, so each fetch occupies its pool thread
   until the request total timeout. */
typedef struct {
    RegressionSocket listener;
    int port;
} HoldListener;

static int hold_listener_start(HoldListener *hold) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
#if defined(_WIN32)
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    hold->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (hold->listener == REGRESSION_INVALID_SOCKET) {
        return 0;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    if (bind(hold->listener, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(hold->listener, 128) != 0 ||
        getsockname(hold->listener,
                    (struct sockaddr *)&address,
                    &address_length) != 0) {
        regression_close(hold->listener);
        return 0;
    }
    hold->port = (int)ntohs(address.sin_port);
    return 1;
}

/* Pool threads the saturation phases must occupy: the
   validated UV_THREADPOOL_SIZE when the operator set one,
   else the libuv default 4. Above 64 the saturation
   phases are skipped rather than spawning hundreds of
   held connections; the validator and concurrency phases
   still run. */
static int pool_size_for_test(void) {
    const char *value = getenv("UV_THREADPOOL_SIZE");
    if (value == NULL ||
        !freya_vm_threadpool_size_valid(value)) {
        return 4;
    }
    return atoi(value);
}

#define BLOCKER_SOURCE                                                    \
    "import std::async from std as async\n"                               \
    "import std::fs from std as fs\n"                                     \
    "import std::https from std as https\n"                               \
    "private async function blocker(port: integer) "                      \
    "-> Future<boolean>:\n"                                               \
    "\tvariable result: Result<string, string> = await "                  \
    "https::request_async(\"GET\", "                                      \
    "\"http://127.0.0.1:{port}/hold\", [], \"\", 0, false, "              \
    "\"\", \"\", \"\", \"\", false, 0, 0, 2000, \"auto\", "               \
    "\"\", \"\", \"\", false, [])\n"                                      \
    "\treturn result.is_failure()\n"                                       \
    "end\n"

void test_regression_154_threadpool_queue_work(void) {
    HoldListener hold;
    int pool = pool_size_for_test();
    char source[8192];
    struct timespec start;

    /* The exact validation table: unset is the default,
       digits from 1 to 1024 are accepted, and everything
       libuv would silently reinterpret is rejected. */
    TEST_ASSERT_TRUE(freya_vm_threadpool_size_valid(NULL));
    TEST_ASSERT_TRUE(freya_vm_threadpool_size_valid("1"));
    TEST_ASSERT_TRUE(freya_vm_threadpool_size_valid("4"));
    TEST_ASSERT_TRUE(freya_vm_threadpool_size_valid("0004"));
    TEST_ASSERT_TRUE(freya_vm_threadpool_size_valid("1024"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid(""));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("0"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("0000"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("-1"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("+4"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid(" 4"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("4 "));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("4abc"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("abc"));
    TEST_ASSERT_FALSE(freya_vm_threadpool_size_valid("1025"));
    TEST_ASSERT_FALSE(
        freya_vm_threadpool_size_valid("99999999999999999999"));

    TEST_ASSERT_TRUE(hold_listener_start(&hold));
    remove("freya-regression-154-queued.txt");
    remove("freya-regression-154-destroy.txt");

    if (pool <= 64) {
        /* Saturation: every pool thread held by a fetch
           that cannot answer, a write queued behind them,
           then cancelled. The write must never run: after
           the blockers time out the file is still absent,
           and the same write queued afterwards lands. */
        snprintf(
            source, sizeof source,
            BLOCKER_SOURCE
            "private async function run(port: integer, "
            "blockers: integer) -> Future<void>:\n"
            "\tmutable variable tasks: Task<boolean>[] = []\n"
            "\tmutable variable i: integer = 0\n"
            "\twhile i < blockers:\n"
            "\t\ttasks.push(spawn(blocker(port)))\n"
            "\t\ti = i + 1\n"
            "\tend\n"
            "\tawait async::sleep(200)\n"
            "\tvariable write_task: Task<Result<integer, "
            "string>> = spawn(fs::write_async("
            "\"freya-regression-154-queued.txt\", \"queued\"))\n"
            "\tawait async::sleep(50)\n"
            "\tprint(write_task.cancel())\n"
            "\tawait async::sleep(50)\n"
            "\tprint(write_task.is_done())\n"
            "\tmutable variable failures: integer = 0\n"
            "\tfor task: Task<boolean> in tasks:\n"
            "\t\tif await task:\n"
            "\t\t\tfailures = failures + 1\n"
            "\t\tend\n"
            "\tend\n"
            "\tprint(failures)\n"
            "\tprint(fs::read("
            "\"freya-regression-154-queued.txt\")"
            ".is_failure())\n"
            "\tmatch await fs::write_async("
            "\"freya-regression-154-queued.txt\", \"landed\"):\n"
            "\t\tcase Success(bytes):\n"
            "\t\t\tprint(bytes)\n"
            "\t\tend\n"
            "\t\tcase Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tend\n"
            "\tend\n"
            "\tprint(fs::read("
            "\"freya-regression-154-queued.txt\")"
            ".value_or(\"missing\"))\n"
            "end\n"
            "private function main() -> void:\n"
            "\tblock_on(run(%d, %d))\n"
            "end\n",
            hold.port, pool);
        timespec_get(&start, TIME_UTC);
        {
            char expected[128];
            snprintf(expected, sizeof expected,
                     "true\ntrue\n%d\ntrue\n6\nlanded\n", pool);
            expect_output(source, expected);
        }
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 15000);
        remove("freya-regression-154-queued.txt");
    }

    /* Running cancellation: the fetch is already on a pool
       thread, so cancelling completes the future at once,
       runs the deferred cleanup once, and discards the
       result when the transfer times out in the
       background. block_on must not wait out the timeout. */
    snprintf(
        source, sizeof source,
        BLOCKER_SOURCE
        "private async function slow(port: integer) "
        "-> Future<boolean>:\n"
        "\tdefer print(\"defer slow\")\n"
        "\treturn await blocker(port)\n"
        "end\n"
        "private async function run(port: integer) "
        "-> Future<void>:\n"
        "\tvariable task: Task<boolean> = spawn(slow(port))\n"
        "\tawait async::sleep(200)\n"
        "\tprint(task.cancel())\n"
        "\tawait async::sleep(50)\n"
        "\tprint(task.is_done())\n"
        "\tprint(\"run done\")\n"
        "end\n"
        "private function main() -> void:\n"
        "\tblock_on(run(%d))\n"
        "\tprint(\"main done\")\n"
        "end\n",
        hold.port);
    timespec_get(&start, TIME_UTC);
    expect_output(source,
                  "true\ndefer slow\ntrue\nrun done\nmain done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 1500);

    /* Concurrency beyond the pool size: file writes and
       reads queue behind each other and behind HTTP
       fetches, and every result lands exactly once. */
    {
        RegressionServer server;
        const char *responses[4];
        int i;
        for (i = 0; i < 4; i++) {
            responses[i] =
                "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
                "Connection: close\r\n\r\nok";
        }
        TEST_ASSERT_TRUE(
            regression_server_start(&server, 4, responses));
        snprintf(
            source, sizeof source,
            "import std::fs from std as fs\n"
            "import std::https from std as https\n"
            "private async function writer(n: integer) "
            "-> Future<integer>:\n"
            "\tvariable written: Result<integer, string> = "
            "await fs::write_async("
            "\"freya-regression-154-{n}.txt\", \"data-{n}\")\n"
            "\tvariable read_back: Result<string, string> = "
            "await fs::read_async("
            "\"freya-regression-154-{n}.txt\")\n"
            "\tif written.is_failure() or "
            "read_back.value_or(\"\") != \"data-{n}\":\n"
            "\t\treturn -1\n"
            "\tend\n"
            "\treturn written.value_or(0)\n"
            "end\n"
            "private async function fetch(port: integer) "
            "-> Future<string>:\n"
            "\tvariable result: Result<string, string> = "
            "await https::request_async(\"GET\", "
            "\"http://127.0.0.1:{port}/ok\", [], \"\", 0, "
            "false, \"\", \"\", \"\", \"\", false, 0, 0, 0, "
            "\"auto\", \"\", \"\", \"\", false, [])\n"
            "\treturn result.value_or(\"ERR\")\n"
            "end\n"
            "private async function run(port: integer) "
            "-> Future<void>:\n"
            "\tmutable variable writers: Task<integer>[] = []\n"
            "\tmutable variable fetches: Task<string>[] = []\n"
            "\tmutable variable i: integer = 0\n"
            "\twhile i < 24:\n"
            "\t\twriters.push(spawn(writer(i)))\n"
            "\t\ti = i + 1\n"
            "\tend\n"
            "\ti = 0\n"
            "\twhile i < 4:\n"
            "\t\tfetches.push(spawn(fetch(port)))\n"
            "\t\ti = i + 1\n"
            "\tend\n"
            "\tmutable variable total: integer = 0\n"
            "\tfor task: Task<integer> in writers:\n"
            "\t\ttotal = total + await task\n"
            "\tend\n"
            "\tprint(total)\n"
            "\tfor task: Task<string> in fetches:\n"
            "\t\tprint(await task)\n"
            "\tend\n"
            "end\n"
            "private function main() -> void:\n"
            "\tblock_on(run(%d))\n"
            "end\n",
            server.port);
        expect_output(source, "158\nok\nok\nok\nok\n");
        regression_server_join(&server);
        for (i = 0; i < 24; i++) {
            char path[64];
            snprintf(path, sizeof path,
                     "freya-regression-154-%d.txt", i);
            remove(path);
        }
    }

    if (pool <= 64) {
        /* Destroy with queued and running work: the
           blockers are running, the write is queued behind
           them, and main returns while all of it is still
           pending. The spawned drop cancels the queued
           write so it never runs, destroy detaches the
           running fetches instead of waiting out their
           timeout, and the next VM queues work normally. */
        snprintf(
            source, sizeof source,
            BLOCKER_SOURCE
            "private async function run(port: integer, "
            "blockers: integer) -> Future<void>:\n"
            "\tmutable variable i: integer = 0\n"
            "\twhile i < blockers:\n"
            "\t\tvariable held: Task<boolean> = "
            "spawn(blocker(port))\n"
            "\t\ti = i + 1\n"
            "\tend\n"
            "\tawait async::sleep(200)\n"
            "\tvariable write_task: Task<Result<integer, "
            "string>> = spawn(fs::write_async("
            "\"freya-regression-154-destroy.txt\", "
            "\"destroy\"))\n"
            "\tawait async::sleep(100)\n"
            "end\n"
            "private function main() -> void:\n"
            "\tblock_on(run(%d, %d))\n"
            "\tprint(\"main done\")\n"
            "end\n",
            hold.port, pool);
        timespec_get(&start, TIME_UTC);
        expect_output(source, "main done\n");
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 1500);
        /* Let the detached transfers time out and the
           reaper close the loop, then prove the queued
           write never landed and the pool still serves a
           fresh VM. */
        sleep_ms(2500);
        {
            FILE *file =
                fopen("freya-regression-154-destroy.txt", "rb");
            TEST_ASSERT_NULL(file);
        }
        expect_output(
            "import std::fs from std as fs\n"
            "private async function run() -> Future<void>:\n"
            "\tmatch await fs::write_async("
            "\"freya-regression-154-destroy.txt\", \"after\"):\n"
            "\t\tcase Success(bytes):\n"
            "\t\t\tprint(bytes)\n"
            "\t\tend\n"
            "\t\tcase Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tend\n"
            "\tend\n"
            "end\n"
            "private function main() -> void:\n"
            "\tblock_on(run())\n"
            "end\n",
            "5\n");
        remove("freya-regression-154-destroy.txt");
    }

    regression_close(hold.listener);
}
