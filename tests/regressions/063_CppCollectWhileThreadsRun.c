#include "unity.h"
#include "cpp_program.h"

/* Regression: generated cycle collection paused while any
   other thread ran, so garbage created by a worker was
   collected only after every thread finished. The worker
   below leaves a suspended-generator cycle behind and then
   blocks on a channel; the main thread's allocation
   pressure must collect the cycle while the worker is
   blocked, printing the cleanup before "main-after", and
   the worker must then complete normally through the join.
   Before the fix the cleanup printed only at shutdown,
   after the join result. */
void test_regression_063_cpp_collect_while_threads_run(void) {
    const char *source =
        "private generator function gen(holder: Iterator<int>[]) -> Iterator<int>:\n"
        "\tdefer print(\"gen-cleanup\")\n"
        "\tmutable var xs: Iterator<int>[] = holder\n"
        "\tyield 1\n"
        "\tyield 2\n"
        "end\n"
        "private function pull(it: Iterator<int>) -> void:\n"
        "\tfor x: int in it:\n"
        "\t\tbreak\n"
        "\tend\n"
        "end\n"
        "private function make_cycle() -> void:\n"
        "\tmutable var holder: Iterator<int>[] = [gen([])]\n"
        "\tmutable var it: Iterator<int> = gen(holder)\n"
        "\tholder[0] = it\n"
        "\tpull(it)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar ready: Channel<int> = Channel<int>::unbounded()\n"
        "\tvar release: Channel<int> = Channel<int>::unbounded()\n"
        "\tvar handle: JoinHandle<int> = thread_spawn(anonymous function [capture ready, release] () -> int:\n"
        "\t\tmake_cycle()\n"
        "\t\tready.send(1)\n"
        "\t\tmatch release.recv():\n"
        "\t\t\tSome(v):\n"
        "\t\t\t\treturn v\n"
        "\t\t\tend\n"
        "\t\t\tNone:\n"
        "\t\t\t\treturn -1\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\tend)\n"
        "\tprint(ready.recv().unwrap_or(-1))\n"
        "\tfor i: int in 0..30000:\n"
        "\t\tmutable var junk: int[] = [i, i + 1]\n"
        "\t\tif junk[0] == -1:\n"
        "\t\t\tprint(junk[1])\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(\"main-after\")\n"
        "\trelease.send(7)\n"
        "\tprint(handle.join().unwrap_or(-1))\n"
        "end\n";
    char *generated = cpp_regression_generate(source);
    char *out = NULL;
    char *err = NULL;
    int status = cpp_regression_build_run("063", generated,
                                          NULL, &out, &err);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, err);
    TEST_ASSERT_EQUAL_STRING("1\ngen-cleanup\nmain-after\n7\n", out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(generated);
    free(out);
    free(err);
}
