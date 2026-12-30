#include "freya/gc.h"
#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a hot closure call through a captured mutable
   cell or a captured REFERENCE binding paid the full shared
   call path on every iteration - the CALL_VALUE helper, the
   enter-function branch chain with its compile check and
   repeated code-kind queries through the JIT interface, and
   general-frame setup querying the interface again for the
   entry, locals, and operand depth. The lean path keeps the
   exact semantics (captures retained by the callee frame,
   closure released by the caller, recursion and error spans
   unchanged, generator and async callees still packaged by
   the shared enter path) while a compiled normal callee is
   entered directly. The allocation bound proves the hot
   loop allocates no heap object per call, and the tier
   bound proves the closure bodies run native rather than
   falling back to the VM. */

static RunResult run_trips(int trips, int jit_enabled) {
    char source[8192];
    snprintf(
        source, sizeof source,
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE m: integer = 0\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = m\n"
        "\tIMMUTABLE VALUE VARIABLE bump_ref: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE IMMUTABLE REFERENCE alias () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND alias + 2 TO alias\n"
        "\t\tRETURN alias\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n (IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer THEN x + n\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN %d:\n"
        "\t\tBIND total + bump() + bump_ref() + add(i) "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(n)\n"
        "\tprint(m)\n"
        "END FUNCTION main\n",
        trips);
    return run_source_options(source, jit_enabled, 1);
}

void test_regression_203_closure_call_overhead(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult small = run_trips(2000, 1);
    size_t allocations_small = freya_runtime_total_allocations();
    RunResult hot = run_trips(20000, 1);
    size_t allocations_hot = freya_runtime_total_allocations();
    RunResult hot_vm = run_trips(20000, 0);
    /* Per trip i (0-based): bump returns i + 1, bump_ref
       returns 2i + 2, add(i) reads n = i + 1 and returns
       2i + 1; the sum over 20000 trips is
       5 * (0 + ... + 19999) + 4 * 20000 = 1000030000. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1000030000\n20000\n40000\n",
                             hot.output);
    TEST_ASSERT_EQUAL_INT(hot_vm.status, hot.status);
    TEST_ASSERT_EQUAL_STRING(hot_vm.output, hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.diagnostics,
                             hot.diagnostics);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, small.status,
                                  small.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        1, hot.stats.jit_compiled,
        "hot leaf closures were not inlined into main");
    TEST_ASSERT_TRUE_MESSAGE(
        hot.stats.jit_calls < 10,
        "inlined closure calls still entered native frames");
    /* Ten times the trips must not allocate per call: the
       frame buffers recycle through the pool and captures
       are retained, never copied. Compilation of the same
       program shape is already paid by the small run, so
       the delta is the hot loop alone. */
    {
        char message[128];
        size_t delta = allocations_hot - allocations_small;
        snprintf(message, sizeof message,
                 "hot closure loop allocated per call: "
                 "%zu allocations over 20000 trips",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
    }
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
    (void)allocations_small;
    (void)allocations_hot;
#endif
    /* A closure that fails keeps its error span and message
       through the lean path, and a recursive closure still
       hits the shared recursion limit instead of entering
       native code without bound. */
    {
        RunResult failing = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
            "\tIMMUTABLE VALUE VARIABLE boom: Function() RETURNS IMMUTABLE VALUE integer = "
            "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND n + 1 TO n\n"
            "\t\tRETURN 10 / (n - 1)\n"
            "\tEND\n"
            "\tprint(boom())\n"
            "END FUNCTION main\n",
            1, 1);
        RunResult failing_vm = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
            "\tIMMUTABLE VALUE VARIABLE boom: Function() RETURNS IMMUTABLE VALUE integer = "
            "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND n + 1 TO n\n"
            "\t\tRETURN 10 / (n - 1)\n"
            "\tEND\n"
            "\tprint(boom())\n"
            "END FUNCTION main\n",
            0, 1);
        TEST_ASSERT_EQUAL_INT(1, failing.status);
        TEST_ASSERT_EQUAL_INT(failing_vm.status,
                              failing.status);
        TEST_ASSERT_EQUAL_STRING(failing_vm.output,
                                 failing.output);
        TEST_ASSERT_EQUAL_STRING(failing_vm.diagnostics,
                                 failing.diagnostics);
    }
    /* Generator and async function values called through a
       variable still package an Iterator and a Future on
       the shared enter path, never the lean direct entry,
       and a self-recursive closure still stops at the
       shared recursion limit with the VM diagnostic. */
    {
        const char *packaged =
            "FROM std::asynchronous IMPORT block_on_task\n"
            "PRIVATE GENERATOR FUNCTION squares(IMMUTABLE VALUE limit: integer) "
            "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
            "\tFOR IMMUTABLE VALUE i: integer IN 0..limit:\n"
            "\t\tYIELD i * i\n"
            "\tEND\n"
            "END FUNCTION squares\n"
            "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) "
            "RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\tRETURN x * 2\n"
            "END FUNCTION fetch\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE gen: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
            "Iterator OF integer = squares\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 100:\n"
            "\t\tBIND total + gen(4).sum() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tIMMUTABLE VALUE VARIABLE fut: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
            "Future OF integer = fetch\n"
            "\tprint(block_on_task(fut(21)))\n"
            "END FUNCTION main\n";
        RunResult jit = run_source_options(packaged, 1, 1);
        RunResult vm = run_source_options(packaged, 0, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1400\n42\n", jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.diagnostics,
                                 jit.diagnostics);
    }
    {
        const char *recursive =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE dive: Function(IMMUTABLE VALUE integer) "
            "RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE dive "
            "(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN dive(n + 1)\n"
            "\tprint(dive(0))\n"
            "END FUNCTION main\n";
        RunResult jit = run_source_options(recursive, 1, 1);
        RunResult vm = run_source_options(recursive, 0, 1);
        TEST_ASSERT_EQUAL_INT(1, jit.status);
        TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.diagnostics,
                                 jit.diagnostics);
        TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics,
                                    "recursion limit"));
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
