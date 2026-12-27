#include "../test_util.h"
#include "http_server.h"
#include "unity.h"
#include "vm/internal.h"

#include <time.h>

/* Regression: async file work queues on the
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
   Saturation uses file writes to FIFOs, whose fopen
   blocks until a reader opens the other end, occupying
   every pool thread: a write queued behind them and then
   cancelled must never run, and VM destroy with queued
   and running work must return promptly, drop the queued
   write, and leave the pool usable for the next VM.
   Async HTTPS no longer occupies the pool (regression
   156), so it cannot saturate it here; the FIFO phases
   are POSIX-only and skipped on Windows, which has no
   FIFO file shape. A running HTTPS request cancelled
   must complete its future at once, and concurrent file
   and HTTPS work beyond the pool size must all
   complete. */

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
    "import std::asynchronous from std as asynchronous\n"                               \
    "import std::fs from std as fs\n"                                     \
    "import std::https from std as https\n"                               \
    "private asynchronous function blocker(port: integer) "                      \
    "returns Future<boolean>:\n"                                               \
    "\tvariable result: Result<string, string> = await "                  \
    "https::request_asynchronous(\"GET\", "                                      \
    "\"http://127.0.0.1:{port}/hold\", [], \"\", 0, false, "              \
    "\"\", \"\", \"\", \"\", false, 0, 0, 2000, \"auto\", "               \
    "\"\", \"\", \"\", false, [])\n"                                      \
    "\treturn result.is_failure()\n"                                       \
    "end\n"

void test_regression_154_threadpool_queue_work(void) {
    RegressionHoldListener hold;
    int pool = pool_size_for_test();
    char source[8192];
    /* Only the POSIX FIFO phases size by the pool. */
    (void)pool;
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

    TEST_ASSERT_TRUE(regression_hold_listener_start(&hold));
    remove("freya-regression-154-queued.txt");
    remove("freya-regression-154-destroy.txt");

#if !defined(_WIN32)
    if (pool <= 64) {
        /* Saturation: every pool thread held by a FIFO
           write blocked in fopen, a write queued behind
           them, then cancelled. The queued write must
           never run: after the readers release the FIFO
           writers the file is still absent, and the same
           write queued afterwards lands. */
        RegressionFifoBlockers fifos;
        TEST_ASSERT_TRUE(regression_fifo_blockers_start(
            &fifos, "154", pool, 1500));
        snprintf(
            source, sizeof source,
            "import std::asynchronous from std as asynchronous\n"
            "import std::fs from std as fs\n"
            "private asynchronous function fifo_writer(n: integer) "
            "returns Future<boolean>:\n"
            "\tvariable result: Result<integer, string> = "
            "await fs::write_asynchronous("
            "\"freya-regression-fifo-154-{n}\", \"fifo\")\n"
            "\treturn result.is_success()\n"
            "end\n"
            "private asynchronous function run(blockers: integer) "
            "returns Future<void>:\n"
            "\tmutable variable tasks: Task<boolean>[] = []\n"
            "\tmutable variable i: integer = 0\n"
            "\twhile i < blockers:\n"
            "\t\ttasks.push(spawn(fifo_writer(i)))\n"
            "\t\ti = i + 1\n"
            "\tend\n"
            "\tawait asynchronous::sleep(200)\n"
            "\tvariable write_task: Task<Result<integer, "
            "string>> = spawn(fs::write_asynchronous("
            "\"freya-regression-154-queued.txt\", \"queued\"))\n"
            "\tawait asynchronous::sleep(50)\n"
            "\tprint(write_task.cancel())\n"
            "\tawait asynchronous::sleep(50)\n"
            "\tprint(write_task.is_done())\n"
            "\tmutable variable successes: integer = 0\n"
            "\tfor task: Task<boolean> in tasks:\n"
            "\t\tif await task:\n"
            "\t\t\tsuccesses = successes + 1\n"
            "\t\tend\n"
            "\tend\n"
            "\tprint(successes)\n"
            "\tprint(fs::read("
            "\"freya-regression-154-queued.txt\")"
            ".is_failure())\n"
            "\tmatch await fs::write_asynchronous("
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
            "private function main() returns void:\n"
            "\tblock_on(run(%d))\n"
            "end\n",
            pool);
        timespec_get(&start, TIME_UTC);
        {
            char expected[128];
            snprintf(expected, sizeof expected,
                     "true\ntrue\n%d\ntrue\n6\nlanded\n", pool);
            expect_output(source, expected);
        }
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 15000);
        regression_fifo_blockers_join(&fifos);
        remove("freya-regression-154-queued.txt");
    }
#endif

    /* Running cancellation: cancelling completes the
       future at once, runs the deferred cleanup once, and
       removes the transfer from the multi handle.
       block_on must not wait out the timeout. */
    snprintf(
        source, sizeof source,
        BLOCKER_SOURCE
        "private asynchronous function slow(port: integer) "
        "returns Future<boolean>:\n"
        "\tdefer print(\"defer slow\")\n"
        "\treturn await blocker(port)\n"
        "end\n"
        "private asynchronous function run(port: integer) "
        "returns Future<void>:\n"
        "\tvariable task: Task<boolean> = spawn(slow(port))\n"
        "\tawait asynchronous::sleep(200)\n"
        "\tprint(task.cancel())\n"
        "\tawait asynchronous::sleep(50)\n"
        "\tprint(task.is_done())\n"
        "\tprint(\"run done\")\n"
        "end\n"
        "private function main() returns void:\n"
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
            "private asynchronous function writer(n: integer) "
            "returns Future<integer>:\n"
            "\tvariable written: Result<integer, string> = "
            "await fs::write_asynchronous("
            "\"freya-regression-154-{n}.txt\", \"data-{n}\")\n"
            "\tvariable read_back: Result<string, string> = "
            "await fs::read_asynchronous("
            "\"freya-regression-154-{n}.txt\")\n"
            "\tif written.is_failure() or "
            "read_back.value_or(\"\") != \"data-{n}\":\n"
            "\t\treturn -1\n"
            "\tend\n"
            "\treturn written.value_or(0)\n"
            "end\n"
            "private asynchronous function fetch(port: integer) "
            "returns Future<string>:\n"
            "\tvariable result: Result<string, string> = "
            "await https::request_asynchronous(\"GET\", "
            "\"http://127.0.0.1:{port}/ok\", [], \"\", 0, "
            "false, \"\", \"\", \"\", \"\", false, 0, 0, 0, "
            "\"auto\", \"\", \"\", \"\", false, [])\n"
            "\treturn result.value_or(\"ERR\")\n"
            "end\n"
            "private asynchronous function run(port: integer) "
            "returns Future<void>:\n"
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
            "private function main() returns void:\n"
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

#if !defined(_WIN32)
    if (pool <= 64) {
        /* Destroy with queued and running work: the FIFO
           writes are running, the write is queued behind
           them, and main returns while all of it is still
           pending. The spawned drop cancels the queued
           write so it never runs, destroy detaches the
           running writes instead of waiting for a reader,
           and the next VM queues work normally. */
        RegressionFifoBlockers fifos;
        TEST_ASSERT_TRUE(regression_fifo_blockers_start(
            &fifos, "154d", pool, 1500));
        snprintf(
            source, sizeof source,
            "import std::asynchronous from std as asynchronous\n"
            "import std::fs from std as fs\n"
            "private asynchronous function fifo_writer(n: integer) "
            "returns Future<boolean>:\n"
            "\tvariable result: Result<integer, string> = "
            "await fs::write_asynchronous("
            "\"freya-regression-fifo-154d-{n}\", \"fifo\")\n"
            "\treturn result.is_success()\n"
            "end\n"
            "private asynchronous function run(blockers: integer) "
            "returns Future<void>:\n"
            "\tmutable variable i: integer = 0\n"
            "\twhile i < blockers:\n"
            "\t\tvariable held: Task<boolean> = "
            "spawn(fifo_writer(i))\n"
            "\t\ti = i + 1\n"
            "\tend\n"
            "\tawait asynchronous::sleep(200)\n"
            "\tvariable write_task: Task<Result<integer, "
            "string>> = spawn(fs::write_asynchronous("
            "\"freya-regression-154-destroy.txt\", "
            "\"destroy\"))\n"
            "\tawait asynchronous::sleep(100)\n"
            "end\n"
            "private function main() returns void:\n"
            "\tblock_on(run(%d))\n"
            "\tprint(\"main done\")\n"
            "end\n",
            pool);
        timespec_get(&start, TIME_UTC);
        expect_output(source, "main done\n");
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 1500);
        /* Let the readers release the detached writes and
           the reaper close the loop, then prove the queued
           write never landed and the pool still serves a
           fresh VM. */
        regression_fifo_blockers_join(&fifos);
        sleep_ms(500);
        {
            FILE *file =
                fopen("freya-regression-154-destroy.txt", "rb");
            TEST_ASSERT_NULL(file);
        }
        expect_output(
            "import std::fs from std as fs\n"
            "private asynchronous function run() returns Future<void>:\n"
            "\tmatch await fs::write_asynchronous("
            "\"freya-regression-154-destroy.txt\", \"after\"):\n"
            "\t\tcase Success(bytes):\n"
            "\t\t\tprint(bytes)\n"
            "\t\tend\n"
            "\t\tcase Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tend\n"
            "\tend\n"
            "end\n"
            "private function main() returns void:\n"
            "\tblock_on(run())\n"
            "end\n",
            "5\n");
        remove("freya-regression-154-destroy.txt");
    }
#endif

    regression_close(hold.listener);
}
