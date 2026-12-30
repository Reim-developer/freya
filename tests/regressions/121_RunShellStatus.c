#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: process::run_shell returned the raw system()
   wait status as Success: "exit 3" was Success(768), a shell killed
   by SIGSEGV was Success(11), a missing command was Success(32512),
   and Failure was never produced. Command in the same module
   reports Output.status as the exit code, or -1 when a
   signal killed the child. run_shell now reports that same
   status: Success is the exit code, Success(-1) is death by signal
   (the signal number itself needs Command), a missing
   command is the shell's own 127, and only a shell that
   cannot start at all, or a command string with an embedded
   NUL byte that would silently truncate, is Failure. */

void test_regression_121_run_shell_status(void) {
    RunResult result = run_source(
        "FROM std IMPORT process\n"
        "PRIVATE FUNCTION show(IMMUTABLE VALUE command: string) RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH process::run_shell(command):\n"
        "\t\tCASE Success(IMMUTABLE VALUE status):\n"
        "\t\t\tprint(\"ok {status}\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(\"err {message}\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tshow(\"exit 0\")\n"
        "\tshow(\"exit 3\")\n"
#if !defined(_WIN32)
        "\tshow(\"definitely-not-a-cmd-xyz 2>/dev/null\")\n"
        "\tshow(\"kill -SEGV $$\")\n"
#endif
        "\tshow(\"exit 0\\u{0}junk\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
#if !defined(_WIN32)
    TEST_ASSERT_EQUAL_STRING(
        "ok 0\n"
        "ok 3\n"
        "ok 127\n"
        "ok -1\n"
        "err process::run_shell command contains a NUL byte\n",
        result.output);
#else
    TEST_ASSERT_EQUAL_STRING(
        "ok 0\n"
        "ok 3\n"
        "err process::run_shell command contains a NUL byte\n",
        result.output);
#endif
}
