#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/gc.h"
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
   Statement temporaries also lived until block exit in
   generated code, rooting a dropped generator (and any cycle
   through it) past its drop point. General JIT code queued
   the cycle finalizer but did not drain it before later
   helpers observed the program, so resurrection was invisible
   until shutdown on JIT platforms.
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
    TEST_ASSERT_EQUAL_STRING_MESSAGE(expected_output, result.output,
                                     "VM half");
    if (expected_error != NULL) {
        TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                    expected_error));
    }

    generated = cpp_regression_generate(source);
    status = cpp_regression_build_run(tag, generated, NULL,
                                      &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected_status, status, err);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(expected_output, out,
                                     "generated half");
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
        "private generator function inner() -> Iterator<int>:\n"
        "\tdefer print(\"inner cleanup\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private generator function outer() -> Iterator<int>:\n"
        "\tdefer print(\"outer cleanup\")\n"
        "\tvar it: Iterator<int> = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "\tyield 10\n"
        "\tyield 20\n"
        "end\n"
        "private function work() -> void:\n"
        "\tdefer print(\"work cleanup\")\n"
        "\tvar it: Iterator<int> = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "end\n"
        "private function main() -> void:\n"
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
        "private generator function g() -> Iterator<int>:\n"
        "\tdefer print([1][9])\n"
        "\tdefer print(\"second\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "end\n",
        1, "second\n", "array index 9 is out of bounds");

    check_both(
        "067c",
        "private generator function g() -> Iterator<int>:\n"
        "\tdefer exit(7)\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "end\n",
        7, "", NULL);

    check_both(
        "067d",
        "private function main() -> void:\n"
        "\tdefer print([1][9])\n"
        "\tprint([1][8])\n"
        "end\n",
        1, "", "array index 8 is out of bounds");

    /* The VM allocation interval scales with the live heap,
       which earlier regressions in this process inflate past
       any fixed churn count; a root threshold of 1 collects
       when the cycle becomes unreachable instead. The
       generated program collects at its allocation threshold
       during the churn. The churn loop also makes main
       eligible for eager general JIT compilation, so this
       case covers finalizer draining at JIT helper safepoints
       before len(saved) observes the resurrection. */
    {
        size_t previous = freya_gc_set_root_threshold(1);
        check_both(
        "067e",
        "private function main() -> void:\n"
        "\tmutable var holder: Iterator<int> = [0].map("
        "anonymous function (x: int) -> int => x)\n"
        "\tmutable var saved: Iterator<int>[] = []\n"
        "\tvar make: Function() -> Iterator<int> = generator anonymous function [capture holder, saved] () "
        "-> Iterator<int>:\n"
        "\t\tvar cycle: Iterator<int>[] = [holder]\n"
        "\t\tdefer saved.push(cycle[0])\n"
        "\t\tyield len(cycle)\n"
        "\t\tyield 99\n"
        "\tend\n"
        "\tholder = make()\n"
        "\tprint(holder.take(1).sum())\n"
        "\tholder = [0].map(anonymous function (x: int) -> int => x)\n"
        "\tmutable var sink: int[][] = []\n"
        "\tmutable var i: int = 0\n"
        "\twhile i < 10000:\n"
        "\t\tsink.push([i])\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\tprint(sink[9999][0])\n"
        "\tprint(len(saved))\n"
        "\tif len(saved) > 0:\n"
        "\t\tprint(saved[0].take(1).sum())\n"
        "\tend\n"
        "end\n",
        0, "1\n9999\n1\n0\n", NULL);
        freya_gc_set_root_threshold(previous);
    }

    check_both(
        "067f",
        "private generator function g() -> Iterator<int>:\n"
        "\tdefer print(\"cleanup\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var it: Iterator<int> = [0].map("
        "anonymous function (x: int) -> int => x)\n"
        "\tit = g()\n"
        "\tprint(it.take(1).sum())\n"
        "\tit = [0].map(anonymous function (x: int) -> int => x)\n"
        "\tprint(\"after assign\")\n"
        "\tmutable var jt: Iterator<int> = [g()][0]\n"
        "\tprint(jt.take(1).sum())\n"
        "\tjt = [0].map(anonymous function (x: int) -> int => x)\n"
        "\tprint(\"after decl\")\n"
        "end\n",
        0, "1\ncleanup\nafter assign\n"
           "1\ncleanup\nafter decl\n", NULL);

    check_both(
        "067g",
        "import std::async from std as async\n"
        "private async function work() -> Future<void>:\n"
        "\tdefer print(\"task cleanup\")\n"
        "\tawait async::sleep(1000)\n"
        "\tprint(\"work done\")\n"
        "end\n"
        "private async function run() -> Future<void>:\n"
        "\tvar task: Task<void> = spawn(work())\n"
        "\tawait async::yield_now()\n"
        "\tprint(\"main done\")\n"
        "end\n"
        "private function main() -> void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"after\")\n"
        "end\n",
        0, "main done\ntask cleanup\nafter\n", NULL);
}
