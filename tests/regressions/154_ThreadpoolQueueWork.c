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
    "FROM std IMPORT asynchronous\n"                               \
    "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"      \
    "FROM std IMPORT fs\n"                                     \
    "FROM std IMPORT https\n"                               \
    "PRIVATE ASYNCHRONOUS FUNCTION blocker(IMMUTABLE VALUE port: integer) "                      \
    "RETURNS IMMUTABLE VALUE Future OF boolean:\n"                                               \
    "\tIMMUTABLE VALUE VARIABLE result: Result OF string AND string = AWAIT "                  \
    "https::request_asynchronous(\"GET\", "                                      \
    "\"http://127.0.0.1:{port}/hold\", ARRAY END, EMPTY STRING, 0, FALSE, "              \
    "EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 2000, \"auto\", "               \
    "EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END)\n"                                      \
    "\tRETURN result.is_failure()\n"                                       \
    "END FUNCTION blocker\n"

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
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
            "FROM std IMPORT fs\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fifo_writer(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Future OF boolean:\n"
            "\tIMMUTABLE VALUE VARIABLE result: Result OF integer AND string = AWAIT fs::write_asynchronous(\"freya-regression-fifo-154-{n}\", \"fifo\")\n"
            "\tRETURN result.is_success()\n"
            "END FUNCTION fifo_writer\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE blockers: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF boolean) = ARRAY END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN blockers:\n"
            "\t\ttasks.push(spawn_task(fifo_writer(i)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tAWAIT asynchronous::sleep(200)\n"
            "\tIMMUTABLE VALUE VARIABLE write_task: Task OF (Result OF integer AND string) = spawn_task(fs::write_asynchronous(\"freya-regression-154-queued.txt\", \"queued\"))\n"
            "\tAWAIT asynchronous::sleep(50)\n"
            "\tprint(write_task.cancel())\n"
            "\tAWAIT asynchronous::sleep(50)\n"
            "\tprint(write_task.is_done())\n"
            "\tdetach_task(write_task)\n"
            "\tMUTABLE VALUE VARIABLE successes: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF boolean IN tasks:\n"
            "\t\tIF AWAIT task:\n"
            "\t\t\tBIND successes + 1 TO successes\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tprint(successes)\n"
            "\tprint(fs::read(\"freya-regression-154-queued.txt\").is_failure())\n"
            "\tMATCH AWAIT fs::write_asynchronous(\"freya-regression-154-queued.txt\", \"landed\"):\n"
            "\t\tCASE Success(IMMUTABLE VALUE bytes):\n"
            "\t\t\tprint(bytes)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tprint(fs::read(\"freya-regression-154-queued.txt\").value_or(\"missing\"))\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d))\n"
            "END FUNCTION main\n",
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
       block_on_task must not wait out the timeout. */
    snprintf(
        source, sizeof source,
        BLOCKER_SOURCE
        "PRIVATE ASYNCHRONOUS FUNCTION slow(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF boolean:\n"
        "\tDEFER print(\"defer slow\")\n"
        "\tRETURN AWAIT blocker(port)\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF boolean = spawn_task(slow(port))\n"
        "\tAWAIT asynchronous::sleep(200)\n"
        "\tprint(task.cancel())\n"
        "\tAWAIT asynchronous::sleep(50)\n"
        "\tprint(task.is_done())\n"
        "\tdetach_task(task)\n"
        "\tprint(\"run done\")\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run(%d))\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION main\n",
        hold.port);
    timespec_get(&start, TIME_UTC);
    expect_output(source,
                  "true\n"
                  "defer slow\n"
                  "true\n"
                  "run done\n"
                  "main done\n");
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
            "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
            "FROM std IMPORT fs\n"
            "FROM std IMPORT https\n"
            "PRIVATE ASYNCHRONOUS FUNCTION writer(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\tIMMUTABLE VALUE VARIABLE written: Result OF integer AND string = AWAIT fs::write_asynchronous(\"freya-regression-154-{n}.txt\", \"data-{n}\")\n"
            "\tIMMUTABLE VALUE VARIABLE read_back: Result OF string AND string = AWAIT fs::read_asynchronous(\"freya-regression-154-{n}.txt\")\n"
            "\tIF written.is_failure() OR read_back.value_or(EMPTY STRING) NOT EQUAL \"data-{n}\":\n"
            "\t\tRETURN -1\n"
            "\tEND\n"
            "\tRETURN written.value_or(0)\n"
            "END FUNCTION writer\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF string:\n"
            "\tIMMUTABLE VALUE VARIABLE result: Result OF string AND string = AWAIT https::request_asynchronous(\"GET\", \"http://127.0.0.1:{port}/ok\", ARRAY END, EMPTY STRING, 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END)\n"
            "\tRETURN result.value_or(\"ERR\")\n"
            "END FUNCTION fetch\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE port: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE writers: ARRAY OF (Task OF integer) = ARRAY END\n"
            "\tMUTABLE VALUE VARIABLE fetches: ARRAY OF (Task OF string) = ARRAY END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 24:\n"
            "\t\twriters.push(spawn_task(writer(i)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 4:\n"
            "\t\tfetches.push(spawn_task(fetch(port)))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF integer IN writers:\n"
            "\t\tBIND total + AWAIT task TO total\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tFOR IMMUTABLE VALUE task: Task OF string IN fetches:\n"
            "\t\tprint(AWAIT task)\n"
            "\tEND\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d))\n"
            "END FUNCTION main\n",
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
            "FROM std IMPORT asynchronous\n"
            "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
            "FROM std IMPORT fs\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fifo_writer(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Future OF boolean:\n"
            "\tIMMUTABLE VALUE VARIABLE result: Result OF integer AND string = AWAIT fs::write_asynchronous(\"freya-regression-fifo-154d-{n}\", \"fifo\")\n"
            "\tRETURN result.is_success()\n"
            "END FUNCTION fifo_writer\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE blockers: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN blockers:\n"
            "\t\tIMMUTABLE VALUE VARIABLE held: Task OF boolean = spawn_task(fifo_writer(i))\n"
            "\t\tdetach_task(held)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tAWAIT asynchronous::sleep(200)\n"
            "\tIMMUTABLE VALUE VARIABLE write_task: Task OF (Result OF integer AND string) = spawn_task(fs::write_asynchronous(\"freya-regression-154-destroy.txt\", \"destroy\"))\n"
            "\tAWAIT asynchronous::sleep(100)\n"
            "\tdetach_task(write_task)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(%d))\n"
            "\tprint(\"main done\")\n"
            "END FUNCTION main\n",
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
            "FROM std::asynchronous IMPORT block_on_task\n"
            "FROM std IMPORT fs\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
            "\tMATCH AWAIT fs::write_asynchronous(\"freya-regression-154-destroy.txt\", \"after\"):\n"
            "\t\tCASE Success(IMMUTABLE VALUE bytes):\n"
            "\t\t\tprint(bytes)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n",
            "5\n");
        remove("freya-regression-154-destroy.txt");
    }
#endif

    regression_close(hold.listener);
}
