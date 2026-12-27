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

void test_regression_114_thread_shared_string_constants(void) {
    expect_output(
        "public structure Case:\n"
        "\tpublic field kind: integer\n"
        "\tpublic field name: string\n"
        "\tpublic field source: string\n"
        "\tpublic field args: string[]\n"
        "\tpublic field files: string[]\n"
        "end\n"
        "\n"
        "private function work(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable round: integer = 0\n"
        "\twhile round < n:\n"
        "\t\tmutable variable cases: Case[] = []\n"
        "\t\tmutable variable i: integer = 0\n"
        "\t\twhile i < 40:\n"
        "\t\t\tcases.push(new Case( kind: i, name: \"case-{i}\",\n"
        "\t\t\t\tsource: \"private function main() returns void:\\n\\tprint({i})\\nend\\n\",\n"
        "\t\t\t\targs: [\"one\", \"two\", \"{i}\"], files: [\"a.frey\", \"sub/b.frey\"] ))\n"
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
        "private function main() returns void:\n"
        "\tvariable spawned: JoinHandle<integer> = thread_spawn(\n"
        "\t\tanonymous function () returns integer:\n"
        "\t\t\treturn work(100)\n"
        "\t\tend)\n"
        "\tvariable mine: integer = work(100)\n"
        "\tmatch spawned.join():\n"
        "\t\tcase Success(value):\n"
        "\t\t\tprint(\"total {value + mine}\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(\"error {message}\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "total 554000\n");
}
