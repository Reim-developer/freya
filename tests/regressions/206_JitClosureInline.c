#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a hot call of a known small leaf closure paid
   the CALL_VALUE helper, a native frame, capture
   retain/release, and the RETURN helper on every iteration,
   even when the closure body is a few instructions over a
   captured mutable cell or a captured REFERENCE binding.
   Small leaf closure bodies now splice into general JIT
   callers behind a guard on the closure value itself: a
   matching closure runs inline with its captures bound in
   the inline area, and any other closure value takes the
   shared CALL_VALUE path unchanged. The compiled and call
   counts are the teeth: with inlining, main is the only
   compiled function in the hot program and the loop makes
   no native call; without it, every closure compiles and
   each iteration enters native frames. The allocation
   bound proves the hot loop allocates no heap object per
   call. Capture mutation and aliasing, rebinding the
   closure variable and a captured mutable REFERENCE,
   nested closures, recursion (the limit at an inlined
   site and a self-recursive closure), generator and async
   function values, an error span inside an inlined body,
   on-stack replacement, a queued finalizer, and a closure
   cycle all stay exact against the VM. */

static const char *HOT_SOURCE =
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
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + bump() + bump_ref() + add(i) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(n)\n"
    "\tprint(m)\n"
    "END FUNCTION main\n";

static void expect_matches_vm(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static void expect_error_matches_vm(const char *source,
                                    const char *needle) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics, needle), jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

void test_regression_206_jit_closure_inline(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t allocations_before;
    RunResult hot;
    RunResult hot_vm;
    /* Warm the same program shape so compilation allocations
       are paid before the measured run. */
    {
        RunResult warm = run_source_options(HOT_SOURCE, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                      warm.diagnostics);
    }
    allocations_before = freya_runtime_total_allocations();
    hot = run_source_options(HOT_SOURCE, 1, 1);
    hot_vm = run_source_options(HOT_SOURCE, 0, 1);
    /* Per trip i (0-based): bump returns i + 1, bump_ref
       returns 2i + 2, add(i) reads n = i + 1 and returns
       2i + 1; the sum over 20000 trips is
       5 * (0 + ... + 19999) + 4 * 20000 = 1000030000. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1000030000\n20000\n40000\n",
                             hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.output, hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.diagnostics,
                             hot.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        1, hot.stats.jit_compiled,
        "small leaf closures were not inlined into main");
    TEST_ASSERT_TRUE_MESSAGE(
        hot.stats.jit_calls < 10,
        "inlined closure calls still entered native frames");
    {
        char message[128];
        size_t delta = freya_runtime_total_allocations() -
                       allocations_before;
        snprintf(message, sizeof message,
                 "hot inlined closure loop allocated per call: "
                 "%zu allocations over 20000 trips",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
    }
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
    (void)allocations_before;
#endif

    /* Rebinding the closure variable to a different closure
       (and back) after the call site is known: the guard
       misses and the shared path runs the new body, with
       its own captures. A captured mutable REFERENCE
       rebound outside, and rebound inside the closure,
       retargets exactly as on the VM. */
    expect_matches_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE step: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + step() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 100 TO n\n"
        "\t\tRETURN n\n"
        "\tEND TO step\n"
        "\tprint(step())\n"
        "\tprint(step())\n"
        "\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN n * 2\n"
        "\tEND TO step\n"
        "\tprint(step())\n"
        "\tprint(n)\n"
        "\tMUTABLE VALUE VARIABLE m: integer = 7\n"
        "\tMUTABLE REFERENCE VARIABLE r: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE bump_r: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE r () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND r + 1 TO r\n"
        "\t\tRETURN r\n"
        "\tEND\n"
        "\tprint(bump_r())\n"
        "\tBIND m TO r\n"
        "\tprint(bump_r())\n"
        "\tprint(m)\n"
        "\tprint(n)\n"
        "\tIMMUTABLE VALUE VARIABLE retarget: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE r, MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n TO r\n"
        "\t\tRETURN r\n"
        "\tEND\n"
        "\tprint(retarget())\n"
        "\tprint(bump_r())\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "5050\n200\n300\n600\n300\n301\n8\n8\n301\n301\n302\n302\n");

    /* Nested closures: a closure whose body creates and
       returns a closure, and a closure whose body calls
       another closure, are not leaves; both keep exact
       semantics through the shared path while the leaf
       inner body inlines at its own call site. */
    expect_matches_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 10\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "() RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND n + 1 TO n\n"
        "\t\t\tRETURN n\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Function() RETURNS IMMUTABLE VALUE integer = "
        "outer()\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + inner() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(n)\n"
        "\tIMMUTABLE VALUE VARIABLE twice: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE inner () RETURNS IMMUTABLE VALUE integer "
        "THEN inner() + inner()\n"
        "\tprint(twice())\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "6050\n110\n223\n112\n");

    /* Generator and async function values still package an
       Iterator and a Future on the shared path, never the
       inlined body. */
    expect_matches_vm(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 10\n"
        "\tIMMUTABLE VALUE VARIABLE gen: Function() RETURNS IMMUTABLE VALUE Iterator OF integer "
        "= GENERATOR ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\t\tYIELD n\n"
        "\t\tBIND n + 5 TO n\n"
        "\t\tYIELD n\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tBIND total + gen().sum() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(n)\n"
        "\tIMMUTABLE VALUE VARIABLE fut: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE Future OF "
        "integer = ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tRETURN x + n\n"
        "\tEND\n"
        "\tprint(block_on_task(fut(1)))\n"
        "END FUNCTION main\n",
        "700\n60\n61\n");

    /* An error inside an inlined closure body reports the
       callee span byte for byte as the VM does, after the
       capture mutation that preceded it. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE boom: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN 10 / (n - 1)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tprint(boom())\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "division by zero");

    /* Recursion: the shared depth limit fires at an inlined
       closure site inside a recursive function exactly
       where entering a real frame would fail, and a
       self-recursive closure still stops at the limit with
       the VM diagnostic. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE count: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t\tRETURN count\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE ignored: integer = bump()\n"
        "\tRETURN dive(n + 1)\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(dive(0))\n"
        "END FUNCTION main\n",
        "recursion limit");
    expect_error_matches_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE dive: Function(IMMUTABLE VALUE integer) "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE dive "
        "(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN dive(n + 1)\n"
        "\tprint(dive(0))\n"
        "END FUNCTION main\n",
        "recursion limit");

    /* On-stack replacement into a caller whose loop calls a
       known leaf closure: the resume dispatch enters the
       transformed chunk and the inlined body runs from the
       loop head. */
    {
        const char *source =
            "PRIVATE FUNCTION run() RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
            "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS IMMUTABLE VALUE integer = "
            "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND n + 1 TO n\n"
            "\t\tRETURN n\n"
            "\tEND\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 1000:\n"
            "\t\tIMMUTABLE VALUE VARIABLE ignored: integer = bump()\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN n\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(run())\n"
            "END FUNCTION main\n";
        RunResult jit = run_source_options(source, 1, 32);
        RunResult vm = run_source_options(source, 0, 32);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1000\n", jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.diagnostics,
                                 jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                                 "loop helper never tiered up");
#endif
    }

    /* A finalizer queued by a drop before an inlined closure
       call runs at the call site, before the spliced body,
       in VM order. */
    expect_matches_vm(
        "PRIVATE GENERATOR FUNCTION g(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"cleanup {n}\")\n"
        "\tYIELD n\n"
        "\tYIELD n + 100\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t\tRETURN count\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE it: Iterator OF integer = "
        "ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tBIND g(i) TO it\n"
        "\t\tprint(it.take(1).sum())\n"
        "\t\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION "
        "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x) TO it\n"
        "\t\tprint(bump())\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "0\ncleanup 0\n1\n"
        "1\ncleanup 1\n2\n"
        "2\ncleanup 2\n3\n");

    /* A cycle through a closure capturing the cell that
       stores the closure itself is collected after native
       main drops it; the inlined call in the loop binds the
       same cell. */
    {
        size_t cycle_baseline = freya_runtime_live_objects();
        size_t collected_before =
            freya_gc_cycle_objects_collected();
        RunResult cycle = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE self: Function() RETURNS IMMUTABLE VALUE integer "
            "= ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer THEN 0\n"
            "\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE self () "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tIMMUTABLE VALUE VARIABLE held: Function() RETURNS IMMUTABLE VALUE integer "
            "= self\n"
            "\t\tRETURN 7\n"
            "\tEND TO self\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 100:\n"
            "\t\tBIND total + self() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, cycle.status,
                                      cycle.diagnostics);
        TEST_ASSERT_EQUAL_STRING("700\n", cycle.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            cycle_baseline, freya_runtime_live_objects(),
            "closure cycle leaked after native main");
        TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() >
                         collected_before);
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
