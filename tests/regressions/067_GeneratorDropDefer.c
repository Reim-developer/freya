#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "cpp_program.h"

/* Regression: dropping a suspended generator never ran its
   deferred cleanups in the VM, while generated C++ destroyed
   the coroutine frame and ran them. The generated side also
   suppressed a cleanup error or exit on drop (the exception
   was stored by the promise and never checked), aborted on a
   generator in a reference cycle (the collector cleared the
   defer closure environment before destroying the frame),
   and segfaulted when cleanup resurrected the iterator.
   Ordinary defer error/exit during unwinding aborted the
   generated program instead of suppressing the cleanup
   outcome. Both backends now run drop cleanups exactly once,
   in local declaration order, with first-failure-wins
   semantics, including through cycle collection and
   resurrection, and a started pending task dropped at the
   outermost block_on runs its cleanups as cancellation. */

static void check_both(const char *tag, const char *source,
                       int expected_status,
                       const char *expected_output,
                       const char *expected_error) {
    RunResult result = run_source(source);
    char *generated;
    char *out = NULL;
    char *err = NULL;
    int status;

    TEST_ASSERT_EQUAL_INT_MESSAGE(expected_status, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected_output, result.output);
    if (expected_error != NULL) {
        TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                    expected_error));
    }

    generated = cpp_regression_generate(source);
    status = cpp_regression_build_run(tag, generated, NULL,
                                      &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected_status, status, err);
    TEST_ASSERT_EQUAL_STRING(expected_output, out);
    if (expected_error != NULL) {
        TEST_ASSERT_NOT_NULL(strstr(err, expected_error));
    } else {
        TEST_ASSERT_EQUAL_STRING("", err);
    }
    free(generated);
    free(out);
    free(err);
}

void test_regression_067_generator_drop_defer(void) {
    check_both(
        "067a",
        "generator function inner() -> Iterator<int>:\n"
        "\tdefer print(\"inner cleanup\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "generator function outer() -> Iterator<int>:\n"
        "\tdefer print(\"outer cleanup\")\n"
        "\tlet it: Iterator<int> = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "\tyield 10\n"
        "\tyield 20\n"
        "end\n"
        "function work() -> void:\n"
        "\tdefer print(\"work cleanup\")\n"
        "\tlet it: Iterator<int> = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(outer().take(1).sum())\n"
        "\twork()\n"
        "\tprint(\"after\")\n"
        "end\n",
        0,
        "1\ninner cleanup\nouter cleanup\n10\n"
        "1\ninner cleanup\nwork cleanup\nafter\n",
        NULL);

    check_both(
        "067b",
        "generator function g() -> Iterator<int>:\n"
        "\tdefer print([1][9])\n"
        "\tdefer print(\"second\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "end\n",
        1, "second\n", "array index 9 is out of bounds");

    check_both(
        "067c",
        "generator function g() -> Iterator<int>:\n"
        "\tdefer exit(7)\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "end\n",
        7, "", NULL);

    check_both(
        "067d",
        "function main() -> void:\n"
        "\tdefer print([1][9])\n"
        "\tprint([1][8])\n"
        "end\n",
        1, "", "array index 8 is out of bounds");

    check_both(
        "067e",
        "function main() -> void:\n"
        "\tvar holder: Iterator<int> = [0].map("
        "fn(x: int) -> int => x)\n"
        "\tvar saved: Iterator<int>[] = []\n"
        "\tlet make: fn() -> Iterator<int> = generator fn() "
        "-> Iterator<int>:\n"
        "\t\tlet cycle: Iterator<int>[] = [holder]\n"
        "\t\tdefer saved.push(cycle[0])\n"
        "\t\tyield len(cycle)\n"
        "\t\tyield 99\n"
        "\tend\n"
        "\tholder = make()\n"
        "\tprint(holder.take(1).sum())\n"
        "\tholder = [0].map(fn(x: int) -> int => x)\n"
        "\tvar i: int = 0\n"
        "\twhile i < 5000000:\n"
        "\t\tlet churn: int[] = [i]\n"
        "\t\ti += len(churn)\n"
        "\tend\n"
        "\tprint(len(saved))\n"
        "\tif len(saved) > 0:\n"
        "\t\tprint(saved[0].take(1).sum())\n"
        "\tend\n"
        "end\n",
        0, "1\n1\n0\n", NULL);

    check_both(
        "067f",
        "import \"std/async\" as async\n"
        "async function work() -> Future<void>:\n"
        "\tdefer print(\"task cleanup\")\n"
        "\tawait async::sleep(1000)\n"
        "\tprint(\"work done\")\n"
        "end\n"
        "async function run() -> Future<void>:\n"
        "\tlet task: Task<void> = spawn(work())\n"
        "\tawait async::yield_now()\n"
        "\tprint(\"main done\")\n"
        "end\n"
        "function main() -> void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"after\")\n"
        "end\n",
        0, "main done\ntask cleanup\nafter\n", NULL);
}
