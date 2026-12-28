#define _POSIX_C_SOURCE 200809L

#include "../test_util.h"
#include "unity.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

/* Regression: async child processes on the libuv reactor.
   std/process gains output_async, status_async,
   spawn_async, spawn_piped_async, wait_async,
   write_stdin_async, and read_stdout_async /
   read_stderr_async with the synchronous Result contract,
   driven by uv_spawn and uv_pipe instead of blocking the
   event loop. The phases pin: captured argv, environment,
   stdin, stderr, and exit status; inherited status;
   interactive pipes with a bounded read timeout, close
   twice, wait collecting once, and a stale handle failing;
   cancellation of a command form killing and discarding
   its child while cancellation of a wait or read leaves
   the child usable and retryable; a deadline killing a
   sleeping child (whose own sleep grandchild holds the
   capture pipes) and reporting timed_out promptly;
   concurrent children; spawn failure, bad working
   directory, malformed environment, and synchronous /
   asynchronous cross-form misuse as Failure values; a
   write to a child ignoring stdin reporting a short count
   at its deadline, then kill and wait collecting it; a
   multi-megabyte capture; a spawned command dropped at
   the outermost block_on exit; and VM destroy with a
   child still running killing and reaping it instead of
   hanging or stranding a zombie. The child is the
   platform shell in every phase, so the Windows jobs pin
   the same behavior through CreateProcess under libuv. */

#if defined(_WIN32)
#define CHILD_PROGRAM "cmd"
#define CHILD_ARGS_LINE "\tcmd.args(ARRAY \"/v:on\", \"/c\", script END)\n"
/* cmd expands %line% when it parses the whole /c line,
   before set /p runs, so the echo reads the variable
   through delayed expansion, enabled by the /v:on flag
   in CHILD_ARGS_LINE below: a setlocal on the same line
   runs too late to affect the already parsed line. */
#define SCRIPT_BASIC                                                   \
    "echo out:%FREYA_X%& echo err 1>&2& set /p line=& "                \
    "echo !line!& exit 3"
#define SCRIPT_EXIT5 "exit 5"
#define SCRIPT_SLEEP30 "ping -n 31 127.0.0.1 >nul"
#define SCRIPT_LATER "ping -n 2 127.0.0.1 >nul& echo later"
#define SCRIPT_ECHO                                                    \
    "set /p line=& echo got:!line!& set /p line=& "                    \
    "echo got:!line!& echo done"
#define SCRIPT_DATA "ping -n 2 127.0.0.1 >nul& echo data& echo oops 1>&2"
#define SCRIPT_HUGE                                                    \
    "for /L %i in (1,1,12000) do @echo "                               \
    "01234567890123456789012345678901234567890123456789"               \
    "01234567890123456789012345678901234567890123456789"
#define SCRIPT_OK "echo ok"
/* cmd set /p reads a CRLF-terminated line from a pipe and
   discards an LF-only partial line at end of file, so the
   interactive input carries the platform line ending. */
#define INPUT_HELLO "hello\\r\\n"
#define INPUT_BYE "bye\\r\\n"
#define INPUT_LATE "late\\r\\n"
#define WRITTEN_HELLO "7"
#define WRITTEN_BYE "5"
#else
#define CHILD_PROGRAM "sh"
#define CHILD_ARGS_LINE "\tcmd.args(ARRAY \"-c\", script END)\n"
#define SCRIPT_BASIC                                                   \
    "printf 'out:%s' \\\"$FREYA_X\\\"; printf err >&2; cat; exit 3"
#define SCRIPT_EXIT5 "exit 5"
#define SCRIPT_SLEEP30 "sleep 30"
#define SCRIPT_LATER "sleep 1; printf later"
#define SCRIPT_ECHO                                                    \
    "while IFS= read -r line; do printf 'got:%s\\n' "                  \
    "\\\"$line\\\"; done; printf done"
#define SCRIPT_DATA "sleep 1; printf data; printf oops >&2"
#define SCRIPT_HUGE                                                    \
    "dd if=/dev/zero bs=65536 count=32 2>/dev/null | "                 \
    "tr '\\\\0' x"
#define SCRIPT_OK "printf ok"
#define INPUT_HELLO "hello\\n"
#define INPUT_BYE "bye\\n"
#define INPUT_LATE "late\\n"
#define WRITTEN_HELLO "6"
#define WRITTEN_BYE "4"
#endif

/* The Freya prelude every phase shares: command_for builds
   the platform shell command for one script. */
#define PRELUDE                                                        \
    "IMPORT std::process FROM std AS process\n"                         \
    "IMPORT std::asynchronous FROM std AS asynchronous\n"                             \
    "PRIVATE FUNCTION command_for(script: string) RETURNS "                 \
    "process::Command:\n"                                              \
    "\tMUTABLE VARIABLE cmd: process::Command = "                      \
    "process::command(\"" CHILD_PROGRAM "\")\n"                         \
    CHILD_ARGS_LINE                                                      \
    "\tRETURN cmd\n"                                                   \
    "END FUNCTION command_for\n"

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
    struct timespec pause;
    pause.tv_sec = (time_t)(ms / 1000);
    pause.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&pause, NULL);
#endif
}

void test_regression_158_async_process_reactor(void) {
    struct timespec start;
    timespec_get(&start, TIME_UTC);

    /* Captured output, environment, stdin, stderr, status;
       inherited status; spawn failure shapes. */
    expect_output(
        PRELUDE
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF (Result OF string AND string):\n"
        "\tMUTABLE VARIABLE cmd: process::Command = command_for(\"" SCRIPT_BASIC "\")\n"
        "\tcmd.env(\"FREYA_X\", \"yes\")\n"
        "\tcmd.stdin_data(\"" INPUT_HELLO "\")\n"
        	"\tcmd.timeout_ms(30000)\n"
        	"\tVARIABLE out: process::Output = AWAIT cmd.output_asynchronous() OTHERWISE ERROR\n"
        	"\tprint(out.status)\n"
        	"\tprint(out.stdout.contains(\"out:yes\"))\n"
        	"\tprint(out.stdout.contains(\"hello\"))\n"
        	"\tprint(out.stderr.contains(\"err\"))\n"
        	"\tprint(out.timed_out)\n"
        	"\tVARIABLE status_out: process::Output = AWAIT command_for(\"" SCRIPT_EXIT5 "\").status_asynchronous() OTHERWISE ERROR\n"
        	"\tprint(status_out.status)\n"
        	"\tprint(status_out.stdout)\n"
        	"\tprint((AWAIT process::command(\"freya-no-such-program-xyz\").output_asynchronous()).is_failure())\n"
        	"\tMUTABLE VARIABLE bad_cwd: process::Command = command_for(\"" SCRIPT_OK "\")\n"
        	"\tbad_cwd.current_dir(\"/nonexistent-freya-dir-xyz\")\n"
        	"\tprint((AWAIT bad_cwd.output_asynchronous()).is_failure())\n"
        	"\tMUTABLE VARIABLE bad_env: process::Command = command_for(\"" SCRIPT_OK "\")\n"
        	"\tbad_env.env(EMPTY STRING, \"x\")\n"
        	"\tprint((AWAIT bad_env.output_asynchronous()).is_failure())\n"
        	"\tRETURN Success(\"basic done\")\n"
        	"END FUNCTION run\n"
        	"PRIVATE FUNCTION main() RETURNS void:\n"
        	"\tprint(block_on(run()).value_or(\"failed\"))\n"
        	"END FUNCTION main\n",
        "3\ntrue\ntrue\ntrue\nfalse\n5\n\ntrue\ntrue\ntrue\n"
        "basic done\n");

    /* Interactive pipes: bounded read timeout, write, read,
       close twice, drain to end of file, wait once. */
    expect_output(
        PRELUDE
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF (Result OF string AND string):\n"
        "\tVARIABLE child: process::Child = AWAIT command_for(\"" SCRIPT_ECHO "\").spawn_piped_asynchronous() OTHERWISE ERROR\n"
        	"\tprint(child.id() GREATER THAN 0)\n"
        	"\tVARIABLE early: process::PipeRead = AWAIT child.read_stdout_asynchronous(64, 200) OTHERWISE ERROR\n"
        	"\tprint(early.timed_out)\n"
        	"\tVARIABLE written: integer = AWAIT child.write_stdin_asynchronous(\"" INPUT_HELLO "\", 5000) OTHERWISE ERROR\n"
        	"\tprint(written)\n"
        	"\tMUTABLE VARIABLE seen: string = EMPTY STRING\n"
        	"\tWHILE NOT seen.contains(\"got:hello\"):\n"
        	"\t\tVARIABLE chunk: process::PipeRead = AWAIT child.read_stdout_asynchronous(64, 5000) OTHERWISE ERROR\n"
        	"\t\tBIND seen + chunk.data TO seen\n"
        	"\tEND\n"
        	"\tprint(seen.contains(\"got:hello\"))\n"
        	"\tVARIABLE written2: integer = AWAIT child.write_stdin_asynchronous(\"" INPUT_BYE "\", 5000) OTHERWISE ERROR\n"
        	"\tprint(written2)\n"
        	"\tprint(child.close_stdin().is_success())\n"
        	"\tprint(child.close_stdin().is_success())\n"
        	"\tprint((AWAIT child.write_stdin_asynchronous(\"" INPUT_LATE "\", 1000)).is_failure())\n"
        	"\tMUTABLE VARIABLE rest: string = EMPTY STRING\n"
        	"\tMUTABLE VARIABLE at_eof: boolean = FALSE\n"
        	"\tWHILE NOT at_eof:\n"
        	"\t\tVARIABLE piece: process::PipeRead = AWAIT child.read_stdout_asynchronous(64, 5000) OTHERWISE ERROR\n"
        	"\t\tBIND rest + piece.data TO rest\n"
        	"\t\tBIND piece.eof TO at_eof\n"
        	"\tEND\n"
        	"\tprint(rest.contains(\"got:bye\"))\n"
        	"\tprint(rest.contains(\"done\"))\n"
        	"\tVARIABLE out: process::Output = AWAIT child.wait_asynchronous() OTHERWISE ERROR\n"
        	"\tprint(out.status)\n"
        	"\tprint(child.id())\n"
        	"\tprint((AWAIT child.wait_asynchronous()).is_failure())\n"
        	"\tRETURN Success(\"piped done\")\n"
        	"END FUNCTION run\n"
        	"PRIVATE FUNCTION main() RETURNS void:\n"
        	"\tprint(block_on(run()).value_or(\"failed\"))\n"
        	"END FUNCTION main\n",
        "true\ntrue\n" WRITTEN_HELLO "\ntrue\n" WRITTEN_BYE "\n" "true\ntrue\ntrue\ntrue\n"
        "true\n0\n0\ntrue\npiped done\n");

    /* Cancellation: a command form is killed and discarded,
       a wait and a read leave the child usable. A deadline
       kills a sleeping child and reports timed_out. */
    expect_output(
        PRELUDE
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS Future OF (Result OF process::Output AND string):\n"
        "\tRETURN AWAIT command_for(\"" SCRIPT_SLEEP30 "\").output_asynchronous()\n"
        	"END FUNCTION slow\n"
        	"PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF (Result OF string AND string):\n"
        	"\tVARIABLE task: Task OF (Result OF process::Output AND string) = spawn(slow())\n"
        	"\tAWAIT asynchronous::sleep(100)\n"
        	"\tprint(task.cancel())\n"
        	"\tAWAIT asynchronous::sleep(100)\n"
        	"\tprint(task.is_done())\n"
        	"\tVARIABLE child: process::Child = AWAIT command_for(\"" SCRIPT_LATER "\").spawn_asynchronous() OTHERWISE ERROR\n"
        	"\tVARIABLE wait_task: Task OF (Result OF process::Output AND string) = spawn(child.wait_asynchronous())\n"
        	"\tAWAIT asynchronous::sleep(100)\n"
        	"\tprint(wait_task.cancel())\n"
        	"\tVARIABLE out: process::Output = AWAIT child.wait_timeout_asynchronous(10000) OTHERWISE ERROR\n"
        	"\tprint(out.stdout.contains(\"later\"))\n"
        	"\tVARIABLE piped: process::Child = AWAIT command_for(\"" SCRIPT_DATA "\").spawn_piped_asynchronous() OTHERWISE ERROR\n"
        	"\tVARIABLE read_task: Task OF (Result OF process::PipeRead AND string) = spawn(piped.read_stdout_asynchronous(64, 10000))\n"
        	"\tAWAIT asynchronous::sleep(100)\n"
        	"\tprint(read_task.cancel())\n"
        	"\tVARIABLE out_chunk: process::PipeRead = AWAIT piped.read_stdout_asynchronous(64, 10000) OTHERWISE ERROR\n"
        	"\tprint(out_chunk.data.contains(\"data\"))\n"
        	"\tVARIABLE err_chunk: process::PipeRead = AWAIT piped.read_stderr_asynchronous(64, 10000) OTHERWISE ERROR\n"
        	"\tprint(err_chunk.data.contains(\"oops\"))\n"
        	"\tVARIABLE piped_out: process::Output = AWAIT piped.wait_timeout_asynchronous(10000) OTHERWISE ERROR\n"
        	"\tprint(piped_out.status)\n"
        	"\tMUTABLE VARIABLE deadline_cmd: process::Command = command_for(\"" SCRIPT_SLEEP30 "\")\n"
        	"\tdeadline_cmd.timeout_ms(300)\n"
        	"\tVARIABLE deadline_out: process::Output = AWAIT deadline_cmd.output_asynchronous() OTHERWISE ERROR\n"
        	"\tprint(deadline_out.timed_out)\n"
        	"\tprint(deadline_out.status)\n"
        	"\tRETURN Success(\"cancel done\")\n"
        	"END FUNCTION run\n"
        	"PRIVATE FUNCTION main() RETURNS void:\n"
        	"\tprint(block_on(run()).value_or(\"failed\"))\n"
        	"END FUNCTION main\n",
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n0\ntrue\n"
        "-1\ncancel done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 30000);

    /* Concurrent children, a multi-megabyte capture, a
       write to a child ignoring stdin, and cross-form
       misuse. */
    expect_output(
        PRELUDE
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF (Result OF string AND string):\n"
        "\tMUTABLE VARIABLE children: ARRAY OF process::Child = ARRAY END\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20:\n"
        "\t\tVARIABLE child: process::Child = AWAIT command_for(\"" SCRIPT_LATER "\").spawn_asynchronous() OTHERWISE ERROR\n"
        	"\t\tchildren.push(child)\n"
        	"\t\tBIND i + 1 TO i\n"
        	"\tEND\n"
        	"\tMUTABLE VARIABLE ok_count: integer = 0\n"
        	"\tFOR child: process::Child IN children:\n"
        	"\t\tVARIABLE out: process::Output = AWAIT child.wait_asynchronous() OTHERWISE ERROR\n"
        	"\t\tIF out.stdout.contains(\"later\") AND out.status EQUAL 0:\n"
        	"\t\t\tBIND ok_count + 1 TO ok_count\n"
        	"\t\tEND\n"
        	"\tEND\n"
        	"\tprint(ok_count)\n"
        	"\tMUTABLE VARIABLE huge_cmd: process::Command = command_for(\"" SCRIPT_HUGE "\")\n"
        	"\thuge_cmd.timeout_ms(120000)\n"
        	"\tVARIABLE huge_out: process::Output = AWAIT huge_cmd.output_asynchronous() OTHERWISE ERROR\n"
        	"\tprint(len(huge_out.stdout) GREATER THAN 1000000)\n"
        	"\tprint(huge_out.timed_out)\n"
        	"\tVARIABLE ignoring: process::Child = AWAIT command_for(\"" SCRIPT_SLEEP30 "\").spawn_piped_asynchronous() OTHERWISE ERROR\n"
        	"\tMUTABLE VARIABLE text: string = \"y\"\n"
        	"\tWHILE len(text) LESS THAN 1000000:\n"
        	"\t\tBIND text + text TO text\n"
        	"\tEND\n"
        	"\tVARIABLE written: integer = AWAIT ignoring.write_stdin_asynchronous(text, 400) OTHERWISE ERROR\n"
        	"\tprint(written LESS THAN len(text))\n"
        	"\tprint(ignoring.kill().is_success())\n"
        	"\tVARIABLE killed_out: process::Output = AWAIT ignoring.wait_timeout_asynchronous(10000) OTHERWISE ERROR\n"
        	"\tprint(killed_out.status NOT EQUAL 0)\n"
        	"\tVARIABLE sync_child: process::Child = command_for(\"" SCRIPT_OK "\").spawn() OTHERWISE ERROR\n"
        	"\tprint((AWAIT sync_child.wait_asynchronous()).is_failure())\n"
        	"\tVARIABLE sync_out: process::Output = sync_child.wait() OTHERWISE ERROR\n"
        	"\tprint(sync_out.stdout.contains(\"ok\"))\n"
        	"\tVARIABLE asynchronous_child: process::Child = AWAIT command_for(\"" SCRIPT_OK "\").spawn_piped_asynchronous() OTHERWISE ERROR\n"
        	"\tprint(asynchronous_child.read_stdout(64, 100).is_failure())\n"
        	"\tprint(asynchronous_child.write_stdin(\"x\", 100).is_failure())\n"
        	"\tVARIABLE asynchronous_out: process::Output = asynchronous_child.wait() OTHERWISE ERROR\n"
        	"\tprint(asynchronous_out.stdout.contains(\"ok\"))\n"
        	"\tRETURN Success(\"hostile done\")\n"
        	"END FUNCTION run\n"
        	"PRIVATE FUNCTION main() RETURNS void:\n"
        	"\tprint(block_on(run()).value_or(\"failed\"))\n"
        	"END FUNCTION main\n",
        "20\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\n"
        "true\ntrue\ntrue\nhostile done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 240000);

    /* A spawned command dropped at the outermost block_on
       exit is killed and discarded, not left running. */
    {
        struct timespec phase;
        timespec_get(&phase, TIME_UTC);
        expect_output(
            PRELUDE
            "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS Future OF (Result OF process::Output AND string):\n"
            "\tRETURN AWAIT command_for(\"" SCRIPT_SLEEP30
            "\").output_asynchronous()\n"
            "END FUNCTION slow\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF string:\n"
            "\tVARIABLE task: Task OF (Result OF process::Output AND string) = spawn(slow())\n"
            "\tAWAIT asynchronous::sleep(100)\n"
            "\tRETURN \"dropped\"\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(block_on(run()))\n"
            "END FUNCTION main\n",
            "dropped\n");
        TEST_ASSERT_TRUE(elapsed_ms_since(phase) < 10000);
    }

    /* VM destroy with a child still running: the program
       ends promptly and the child is killed and reaped,
       never a zombie. */
    {
        struct timespec phase;
        RunResult result;
        long pid;
        int gone = 0;
        int waited;
        timespec_get(&phase, TIME_UTC);
        result = run_source(
            PRELUDE
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF (Result OF string AND string):\n"
            "\tVARIABLE child: process::Child = AWAIT command_for(\"" SCRIPT_SLEEP30 "\").spawn_asynchronous() OTHERWISE ERROR\n"
            	"\tprint(child.id())\n"
            	"\tRETURN Success(\"leaving\")\n"
            	"END FUNCTION run\n"
            	"PRIVATE FUNCTION main() RETURNS void:\n"
            	"\tprint(block_on(run()).value_or(\"failed\"))\n"
            	"END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_TRUE(elapsed_ms_since(phase) < 10000);
        pid = strtol(result.output, NULL, 10);
        TEST_ASSERT_TRUE(pid > 0);
        for (waited = 0; waited < 5000 && !gone; waited += 50) {
#if defined(_WIN32)
            HANDLE process = OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                (DWORD)pid);
            if (process == NULL) {
                gone = 1;
            } else {
                DWORD code = 0;
                if (GetExitCodeProcess(process, &code) &&
                    code != STILL_ACTIVE) {
                    gone = 1;
                }
                CloseHandle(process);
            }
#else
            if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) {
                gone = 1;
            }
#endif
            if (!gone) {
                sleep_ms(50);
            }
        }
        TEST_ASSERT_TRUE_MESSAGE(
            gone, "asynchronous child survived VM destroy");
    }
}
