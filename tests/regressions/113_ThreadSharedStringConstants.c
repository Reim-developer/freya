#include "../test_util.h"
#include "unity.h"

/* Regression: string literals live in the compiled program's
   constant pool, shared by every thread VM of that program,
   while refcounts are non-atomic and per-thread. OP_CONST (and
   the JIT's inline retain) handed both threads the same
   FreyaString, so concurrent literal-heavy work on two threads
   raced the shared count: a lost decrement freed the literal
   under the other thread and the heap corrupted (double free,
   unaligned fastbin chunk, 0xC0000374 on Windows). The pool's
   strings are now immortalized at the first thread_spawn, so
   their counts are never touched again. Before the fix this
   program aborted the process within a few rounds; the exact
   total pins that both threads computed over intact literals. */

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

void test_regression_113_thread_shared_string_constants(void) {
    expect_output(
        "public struct Case:\n"
        "\tpublic kind: int\n"
        "\tpublic name: string\n"
        "\tpublic source: string\n"
        "\tpublic args: string[]\n"
        "\tpublic files: string[]\n"
        "end\n"
        "\n"
        "private function work(n: int) -> int:\n"
        "\tmutable var total: int = 0\n"
        "\tmutable var round: int = 0\n"
        "\twhile round < n:\n"
        "\t\tmutable var cases: Case[] = []\n"
        "\t\tmutable var i: int = 0\n"
        "\t\twhile i < 40:\n"
        "\t\t\tcases.push(Case { kind: i, name: \"case-{i}\",\n"
        "\t\t\t\tsource: \"private function main() -> void:\\n\\tprint({i})\\nend\\n\",\n"
        "\t\t\t\targs: [\"one\", \"two\", \"{i}\"], files: [\"a.frey\", \"sub/b.frey\"] })\n"
        "\t\t\ti += 1\n"
        "\t\tend\n"
        "\t\tfor one_case: Case in cases:\n"
        "\t\t\ttotal += len(one_case.name + one_case.source +\n"
        "\t\t\t\tone_case.args.join(\",\"))\n"
        "\t\tend\n"
        "\t\tround += 1\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "\n"
        "private function main() -> void:\n"
        "\tvar spawned: JoinHandle<int> = thread_spawn(\n"
        "\t\tanonymous function () -> int:\n"
        "\t\t\treturn work(100)\n"
        "\t\tend)\n"
        "\tvar mine: int = work(100)\n"
        "\tmatch spawned.join():\n"
        "\t\tOk(value):\n"
        "\t\t\tprint(\"total {value + mine}\")\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(\"error {message}\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "total 514000\n");
}
