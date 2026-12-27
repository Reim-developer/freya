#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/gc.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: dropping a suspended generator never ran its
   deferred cleanups in the VM. Statement temporaries also
   lived until block exit, rooting a dropped generator (and
   any cycle through it) past its drop point. General JIT
   code queued the cycle finalizer but did not drain it
   before later helpers observed the program, so
   resurrection was invisible until shutdown on JIT
   platforms. Drop cleanups now run exactly once, in local
   declaration order, with first-failure-wins semantics,
   including through cycle collection and resurrection, and
   a started pending task dropped at the outermost block_on
   runs its cleanups as cancellation. */

static void check_both(const char *tag, const char *source,
                       int expected_status,
                       const char *expected_output,
                       const char *expected_error) {
    RunResult result = run_source(source);
    (void)tag;
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected_status, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected_output, result.output);
    if (expected_error != NULL) {
        TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                    expected_error));
    }
}

void test_regression_067_generator_drop_defer(void) {
    check_both(
        "067a",
        "private generator function inner() returns Iterator<integer>:\n"
        "\tdefer print(\"inner cleanup\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private generator function outer() returns Iterator<integer>:\n"
        "\tdefer print(\"outer cleanup\")\n"
        "\tvariable it: Iterator<integer> = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "\tyield 10\n"
        "\tyield 20\n"
        "end\n"
        "private function work() returns void:\n"
        "\tdefer print(\"work cleanup\")\n"
        "\tvariable it: Iterator<integer> = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "end\n"
        "private function main() returns void:\n"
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
        "private generator function g() returns Iterator<integer>:\n"
        "\tdefer print([1][9])\n"
        "\tdefer print(\"second\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "end\n",
        1, "second\n", "array index 9 is out of bounds");

    check_both(
        "067c",
        "private generator function g() returns Iterator<integer>:\n"
        "\tdefer exit(7)\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "end\n",
        7, "", NULL);

    check_both(
        "067d",
        "private function main() returns void:\n"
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
        "private function main() returns void:\n"
        "\tmutable variable holder: Iterator<integer> = [0].map("
        "anonymous function (x: integer) returns integer => x)\n"
        "\tmutable variable saved: Iterator<integer>[] = []\n"
        "\tvariable make: Function() returns Iterator<integer> = generator anonymous function [capture holder, saved] () "
        "returns Iterator<integer>:\n"
        "\t\tvariable cycle: Iterator<integer>[] = [holder]\n"
        "\t\tdefer saved.push(cycle[0])\n"
        "\t\tyield len(cycle)\n"
        "\t\tyield 99\n"
        "\tend\n"
        "\tholder = make()\n"
        "\tprint(holder.take(1).sum())\n"
        "\tholder = [0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tmutable variable sink: integer[][] = []\n"
        "\tmutable variable i: integer = 0\n"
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
        "private generator function g() returns Iterator<integer>:\n"
        "\tdefer print(\"cleanup\")\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable it: Iterator<integer> = [0].map("
        "anonymous function (x: integer) returns integer => x)\n"
        "\tit = g()\n"
        "\tprint(it.take(1).sum())\n"
        "\tit = [0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tprint(\"after assign\")\n"
        "\tmutable variable jt: Iterator<integer> = [g()][0]\n"
        "\tprint(jt.take(1).sum())\n"
        "\tjt = [0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tprint(\"after decl\")\n"
        "end\n",
        0, "1\ncleanup\nafter assign\n"
           "1\ncleanup\nafter decl\n", NULL);

    check_both(
        "067g",
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function work() returns Future<void>:\n"
        "\tdefer print(\"task cleanup\")\n"
        "\tawait asynchronous::sleep(1000)\n"
        "\tprint(\"work done\")\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable task: Task<void> = spawn(work())\n"
        "\tawait asynchronous::yield_now()\n"
        "\tprint(\"main done\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"after\")\n"
        "end\n",
        0, "main done\ntask cleanup\nafter\n", NULL);
}
