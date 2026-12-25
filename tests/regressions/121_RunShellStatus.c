#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: process::run_shell returned the raw system()
   wait status as Ok: "exit 3" was Ok(768), a shell killed
   by SIGSEGV was Ok(11), a missing command was Ok(32512),
   and Err was never produced. Command in the same module
   reports Output.status as the exit code, or -1 when a
   signal killed the child. run_shell now reports that same
   status: Ok is the exit code, Ok(-1) is death by signal
   (the signal number itself needs Command), a missing
   command is the shell's own 127, and only a shell that
   cannot start at all, or a command string with an embedded
   NUL byte that would silently truncate, is Err. */

void test_regression_121_run_shell_status(void) {
    RunResult result = run_source(
        "import std::process from std as process\n"
        "private function show(command: string) -> void:\n"
        "\tmatch process::run_shell(command):\n"
        "\t\tOk(status):\n"
        "\t\t\tprint(\"ok {status}\")\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(\"err {message}\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tshow(\"exit 0\")\n"
        "\tshow(\"exit 3\")\n"
#if !defined(_WIN32)
        "\tshow(\"definitely-not-a-cmd-xyz 2>/dev/null\")\n"
        "\tshow(\"kill -SEGV $$\")\n"
#endif
        "\tshow(\"exit 0\\u{0}junk\")\n"
        "end\n");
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
