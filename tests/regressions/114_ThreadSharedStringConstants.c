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
        "PUBLIC STRUCTURE Case:\n"
        "\tPUBLIC MUTABLE VALUE FIELD kind: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC MUTABLE VALUE FIELD source: string\n"
        "\tPUBLIC MUTABLE VALUE FIELD args: ARRAY OF string\n"
        "\tPUBLIC MUTABLE VALUE FIELD files: ARRAY OF string\n"
        "END STRUCTURE Case\n"
        "\n"
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
        "\tWHILE round LESS THAN n:\n"
        "\t\tMUTABLE VALUE VARIABLE cases: ARRAY OF Case = ARRAY END\n"
        "\t\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\t\tWHILE i LESS THAN 40:\n"
        "\t\t\tcases.push(NEW Case( kind: i, name: \"case-{i}\",\n"
        "\t\t\t\tsource: \"private function main() returns void:\\n\\tprint({i})\\nend\\n\",\n"
        "\t\t\t\targs: ARRAY \"one\", \"two\", \"{i}\" END, files: ARRAY \"a.frey\", \"sub/b.frey\" END ))\n"
        "\t\t\tBIND i + 1 TO i\n"
        "\t\tEND\n"
        "\t\tFOR IMMUTABLE VALUE one_case: Case IN cases:\n"
        "\t\t\tBIND total + (len(one_case.name + one_case.source +\n"
        "\t\t\t\tone_case.args.join(\",\"))) TO total\n"
        "\t\tEND\n"
        "\t\tBIND round + 1 TO round\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION work\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE spawned: JoinHandle OF integer = thread_spawn(\n"
        "\t\tANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tRETURN work(100)\n"
        "\t\tEND)\n"
        "\tIMMUTABLE VALUE VARIABLE mine: integer = work(100)\n"
        "\tMATCH spawned.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(\"total {value + mine}\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(\"error {message}\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "total 554000\n");
}
