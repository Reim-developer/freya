#include "unity.h"
#include "../test_util.h"

/* Regression: the VM drained generator-drop finalizers by
   calling freya_vm_drain_finalizers (and its queue scan)
   after every bytecode instruction -- 105M call pairs on a
   5M-iteration scalar loop in the 2026-12-25 audit (P4).
   The dispatch loop now checks the queue length inline and
   calls the drain only when a finalizer is pending. The
   semantics must not move: a cleanup queued by a drop in
   one instruction still runs before the next instruction
   observes the program, in order, every iteration -- not
   deferred to a later safepoint, function exit, or shutdown.
   Regression 067 covers the ordering, error, exit, cycle,
   and resurrection cases; this pins promptness inside a
   loop on the VM and the JIT, plus a scalar checksum after
   the drops so the fast path cannot skip work. */
void test_regression_135_finalizer_drain_promptness(void) {
    const char *source =
        "PRIVATE GENERATOR FUNCTION g(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"cleanup {n}\")\n"
        "\tYIELD n\n"
        "\tYIELD n + 100\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE it: Iterator OF integer = ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tBIND g(i) TO it\n"
        "\t\tprint(it.take(1).sum())\n"
        "\t\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x) TO it\n"
        "\t\tprint(\"after {i}\")\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE j: integer = 0\n"
        "\tWHILE j LESS THAN 100000:\n"
        "\t\tBIND total + j % 97 TO total\n"
        "\t\tBIND j + 1 TO j\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n";
    const char *expected =
        "0\ncleanup 0\nafter 0\n"
        "1\ncleanup 1\nafter 1\n"
        "2\ncleanup 2\nafter 2\n"
        "4799685\ndone\n";
    RunResult plain = run_source_options(source, 0, 1);
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status,
                                  plain.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, plain.output);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
}
