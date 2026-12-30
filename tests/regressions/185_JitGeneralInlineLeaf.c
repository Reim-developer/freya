#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a hot small leaf call on the general path paid a
   whole native frame per call (buffer acquire, locals memset,
   VM stack swap, return helper releasing every local), so a
   REFERENCE-parameter bump in a loop ran slower compiled than
   on the VM even though its body is three instructions. Small
   leaf callees now inline into general callers exactly as they
   already did into scalar callers: locals in an inline area,
   RETURN as a jump to the splice exit, and only the finalizer
   drain and the shared depth check at the call site. The
   compiled and call counts are the teeth: with inlining, main
   is the only compiled function and no native call happens in
   the loop; without it, every leaf compiles and each iteration
   is a native call. Alias mutation, a struct-building leaf, a
   string constant in the callee, an error reported at the
   callee span, the recursion limit at an inlined site, an
   on-stack replacement transfer into inlined code, and a
   finalizer queued before an inlined call all stay exact
   against the VM. */

static const char *INLINE_SOURCE =
    "PRIVATE STRUCTURE Counter:\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Counter\n"
    "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE VALUE void:\n"
    "\tBIND counter.value + 1 TO counter.value\n"
    "END FUNCTION bump\n"
    "PRIVATE FUNCTION bump_int(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tBIND x + 1 TO x\n"
    "\tRETURN x\n"
    "END FUNCTION bump_int\n"
    "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE v: integer) RETURNS IMMUTABLE VALUE Counter:\n"
    "\tRETURN NEW Counter(value: v)\n"
    "END FUNCTION make_counter\n"
    "PRIVATE FUNCTION label() RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"counted\"\n"
    "END FUNCTION label\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE counter: Counter = make_counter(0)\n"
    "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\tbump(counter)\n"
    "\t\tBIND bump_int(n) TO n\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(counter.value)\n"
    "\tprint(n)\n"
    "\tprint(label())\n"
    "END FUNCTION main\n";

void test_regression_185_jit_general_inline_leaf(void) {
    RunResult jit = run_source_options(INLINE_SOURCE, 1, 1);
    RunResult vm = run_source_options(INLINE_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1000\n1000\ncounted\n", jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    /* Main only: bump, bump_int, make_counter, and label are
       spliced into it, so they never compile and the loop
       makes no native call. */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        1, jit.stats.jit_compiled,
        "small leaf callees were not inlined into main");
    TEST_ASSERT_TRUE_MESSAGE(
        jit.stats.jit_calls < 10,
        "inlined leaf calls still entered native frames");
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
#endif

    /* An error inside an inlined body reports the callee span,
       byte for byte as the VM reports it. */
    {
        const char *source =
            "PRIVATE FUNCTION at(IMMUTABLE VALUE xs: ARRAY OF integer, IMMUTABLE VALUE i: integer) "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN xs AT i\n"
            "END FUNCTION at\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
            "ARRAY 1, 2, 3 END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 3:\n"
            "\t\tprint(at(xs, 5))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "END FUNCTION main\n";
        RunResult bad_jit = run_source_options(source, 1, 1);
        RunResult bad_vm = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT(1, bad_jit.status);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(bad_jit.diagnostics, "out of bounds"),
            bad_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(bad_vm.diagnostics,
                                 bad_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(bad_vm.output, bad_jit.output);
    }

    /* The shared depth limit fires at an inlined call site
       exactly where entering a real frame would fail. */
    {
        const char *source =
            "PRIVATE STRUCTURE Counter:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Counter\n"
            "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) "
            "RETURNS IMMUTABLE VALUE void:\n"
            "\tBIND counter.value + 1 TO counter.value\n"
            "END FUNCTION bump\n"
            "PRIVATE FUNCTION dive(IMMUTABLE REFERENCE counter: Counter, "
            "IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE void:\n"
            "\tbump(counter)\n"
            "\tdive(counter, n + 1)\n"
            "END FUNCTION dive\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE counter: Counter = "
            "NEW Counter(value: 0)\n"
            "\tdive(counter, 0)\n"
            "\tprint(counter.value)\n"
            "END FUNCTION main\n";
        RunResult deep_jit = run_source_options(source, 1, 1);
        RunResult deep_vm = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT(1, deep_jit.status);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(deep_jit.diagnostics, "recursion limit"),
            deep_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(deep_vm.diagnostics,
                                 deep_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(deep_vm.output, deep_jit.output);
    }

    /* On-stack replacement: a helper called once tiers up at
       its loop head into code with the leaf inlined, entering
       through the entry map with the inline area below the
       operand stack. */
    {
        const char *source =
            "PRIVATE STRUCTURE Counter:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Counter\n"
            "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) "
            "RETURNS IMMUTABLE VALUE void:\n"
            "\tBIND counter.value + 1 TO counter.value\n"
            "END FUNCTION bump\n"
            "PRIVATE FUNCTION run() RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE counter: Counter = "
            "NEW Counter(value: 0)\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 1000:\n"
            "\t\tbump(counter)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN counter.value\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(run())\n"
            "END FUNCTION main\n";
        RunResult osr_jit = run_source_options(source, 1, 32);
        RunResult osr_vm = run_source_options(source, 0, 32);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, osr_jit.status,
                                      osr_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1000\n", osr_jit.output);
        TEST_ASSERT_EQUAL_STRING(osr_vm.output, osr_jit.output);
        TEST_ASSERT_EQUAL_STRING(osr_vm.diagnostics,
                                 osr_jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(osr_jit.stats.jit_compiled >= 1,
                                 "loop helper never tiered up");
#endif
    }

    /* A finalizer queued by a drop before an inlined call runs
       at the call site, before the spliced body and everything
       after it, in VM order. */
    {
        const char *source =
            "PRIVATE STRUCTURE Counter:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Counter\n"
            "PRIVATE GENERATOR FUNCTION g(IMMUTABLE VALUE n: integer) "
            "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
            "\tDEFER print(\"cleanup {n}\")\n"
            "\tYIELD n\n"
            "\tYIELD n + 100\n"
            "END FUNCTION g\n"
            "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) "
            "RETURNS IMMUTABLE VALUE void:\n"
            "\tBIND counter.value + 1 TO counter.value\n"
            "END FUNCTION bump\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE counter: Counter = "
            "NEW Counter(value: 0)\n"
            "\tMUTABLE VALUE VARIABLE it: Iterator OF integer = "
            "ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
            "RETURNS IMMUTABLE VALUE integer THEN x)\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 3:\n"
            "\t\tBIND g(i) TO it\n"
            "\t\tprint(it.take(1).sum())\n"
            "\t\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION "
            "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x) TO it\n"
            "\t\tbump(counter)\n"
            "\t\tprint(counter.value)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "END FUNCTION main\n";
        const char *expected =
            "0\ncleanup 0\n1\n"
            "1\ncleanup 1\n2\n"
            "2\ncleanup 2\n3\n";
        RunResult fin_jit = run_source_options(source, 1, 1);
        RunResult fin_vm = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, fin_jit.status,
                                      fin_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, fin_jit.output);
        TEST_ASSERT_EQUAL_STRING(fin_vm.output, fin_jit.output);
        TEST_ASSERT_EQUAL_STRING(fin_vm.diagnostics,
                                 fin_jit.diagnostics);
    }
}
