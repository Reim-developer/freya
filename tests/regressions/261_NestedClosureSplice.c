#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a closure that calls a captured closure
   paid a native frame for the outer call on every
   iteration, because the outer body contains a call and
   only leaf callees spliced; the inner call spliced
   inside the outer frame, so one helper call remained.
   A parameter or factory filled with two different
   closures spliced for the first filling and guard-missed
   into the shared helper for the second, and a trait
   method through a dynamic value filled with two
   concrete types did the same. A general callee whose
   calls are direct, method, closure, or dynamic now
   splices as its own inlined transform, with the inner
   splices inside it, and provenance names two candidates
   per site, spliced behind chained guards. The spliced
   frame counts in the shared call depth while its body
   runs, so a nested guard check and a nested guard-miss
   helper enter at exactly the depth a real frame would
   have, at the recursion limit included. The compiled
   and call counts are the teeth: with the nested and
   chained splices the closures and trait methods never
   compile on their own and the hot loops make no native
   call; without them they compile and every iteration
   enters a native frame. The allocation bound proves
   the closure loops allocate no heap object per call. */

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

static const char *COUNTER_FACTORY =
    "PRIVATE FUNCTION make_counter() RETURNS IMMUTABLE VALUE "
    "Function() RETURNS IMMUTABLE VALUE integer:\n"
    "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
    "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND n + 1 TO n\n"
    "\t\tRETURN n\n"
    "\tEND\n"
    "END FUNCTION make_counter\n";

void test_regression_261_nested_closure_splice(void) {
    size_t baseline = freya_runtime_live_objects();
    /* Hot captured closure: the outer closure splices
       into main with the counter splice inside it. */
    {
        static char source[8192];
        RunResult warm;
        RunResult hot;
        size_t allocations_before;
        size_t delta;
        char message[128];
        snprintf(
            source, sizeof source,
            "%s"
            "PRIVATE FUNCTION make_outer() RETURNS IMMUTABLE "
            "VALUE Function() RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tIMMUTABLE VALUE VARIABLE inner: Function() "
            "RETURNS IMMUTABLE VALUE integer = "
            "make_counter()\n"
            "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE "
            "VALUE inner () RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\t\tRETURN inner()\n"
            "\tEND\n"
            "END FUNCTION make_outer\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE outer: Function() "
            "RETURNS IMMUTABLE VALUE integer = make_outer()\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + outer() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            COUNTER_FACTORY);
        warm = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                      warm.diagnostics);
        allocations_before = freya_runtime_total_allocations();
        hot = run_source_options(source, 1, 1);
        delta = freya_runtime_total_allocations() -
                allocations_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200010000\n", hot.output);
#if FREYA_JIT_SUPPORTED
        /* Only main compiles; both factories and both
           closures splice and never compile on their
           own. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "captured closure was not nested-spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "nested-spliced calls still entered native "
            "frames");
        snprintf(message, sizeof message,
                 "hot captured closure loop allocated per "
                 "call: %zu allocations over 20000 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
        (void)delta;
        (void)message;
#endif
    }

    /* Hot wrapper chain: one wrapper closure wrapping a
       wrapper wrapping a wrapper wrapping the counter.
       The guarded candidate repeats in the transform
       chain, so every level splices. */
    {
        static char source[8192];
        RunResult hot;
        snprintf(
            source, sizeof source,
            "%s"
            "PRIVATE FUNCTION wrap(IMMUTABLE VALUE f: "
            "Function() RETURNS IMMUTABLE VALUE integer) "
            "RETURNS IMMUTABLE VALUE Function() RETURNS "
            "IMMUTABLE VALUE integer:\n"
            "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE "
            "VALUE f () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN f()\n"
            "\tEND\n"
            "END FUNCTION wrap\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE outer: Function() "
            "RETURNS IMMUTABLE VALUE integer = "
            "wrap(wrap(wrap(make_counter())))\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + outer() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            COUNTER_FACTORY);
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200010000\n", hot.output);
#if FREYA_JIT_SUPPORTED
        /* Only main compiles; the factories and the
           wrapper chain splice into it. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "wrapper chain was not nested-spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "wrapper chain calls still entered native "
            "frames");
#endif
    }

    /* Hot parameter filled with two different closures:
       both splice behind chained guards in run. */
    {
        static const char *source =
            "PRIVATE FUNCTION make_step(IMMUTABLE VALUE big: "
            "boolean) RETURNS IMMUTABLE VALUE Function() "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
            "\tIF big:\n"
            "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
            "VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\t\tBIND n + 100 TO n\n"
            "\t\t\tRETURN n\n"
            "\t\tEND\n"
            "\tEND\n"
            "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
            "VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND n + 1 TO n\n"
            "\t\tRETURN n\n"
            "\tEND\n"
            "END FUNCTION make_step\n"
            "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
            "Function() RETURNS IMMUTABLE VALUE integer) "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + f() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(run(make_step(FALSE)))\n"
            "\tprint(run(make_step(TRUE)))\n"
            "END FUNCTION main\n";
        RunResult warm = run_source_options(source, 1, 1);
        RunResult hot;
        size_t allocations_before;
        size_t delta;
        char message[128];
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                      warm.diagnostics);
        allocations_before = freya_runtime_total_allocations();
        hot = run_source_options(source, 1, 1);
        delta = freya_runtime_total_allocations() -
                allocations_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200010000\n20001000000\n",
                                 hot.output);
#if FREYA_JIT_SUPPORTED
        /* Only main compiles; make_step splices into it
           and run splices into it with both step closures
           behind the chained guards inside it. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "second closure filling was not spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "second closure filling still entered native "
            "frames");
        snprintf(message, sizeof message,
                 "hot two-closure loops allocated per call: "
                 "%zu allocations over 40000 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
        (void)delta;
        (void)message;
#endif
    }

    /* Hot dynamic parameter filled with two concrete
       types: both trait methods splice behind chained
       guards, mutable self writing back through the
       dynamic value each time. */
    {
        static const char *source =
            "PRIVATE TRAIT Bump:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            "SELF) RETURNS IMMUTABLE VALUE integer\n"
            "END TRAIT Bump\n"
            "PRIVATE STRUCTURE Counter:\n"
            "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
            "END STRUCTURE Counter\n"
            "IMPLEMENT Bump FOR Counter:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            "Counter) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND SELF.n + 1 TO SELF.n\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION bump\n"
            "END IMPLEMENT Counter\n"
            "PRIVATE STRUCTURE Stepper:\n"
            "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
            "END STRUCTURE Stepper\n"
            "IMPLEMENT Bump FOR Stepper:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            "Stepper) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND SELF.n + 100 TO SELF.n\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION bump\n"
            "END IMPLEMENT Stepper\n"
            "PRIVATE FUNCTION run(MUTABLE VALUE item: "
            "SHARED DYNAMIC Bump) RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + item.bump() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(run(NEW Counter(n: 0) AS SHARED "
            "DYNAMIC Bump))\n"
            "\tprint(run(NEW Stepper(n: 0) AS SHARED "
            "DYNAMIC Bump))\n"
            "END FUNCTION main\n";
        RunResult hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200010000\n20001000000\n",
                                 hot.output);
#if FREYA_JIT_SUPPORTED
        /* Only main compiles; run splices into it with
           both trait methods behind the chained guards. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "second concrete type was not spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "second concrete type still entered native "
            "frames");
#endif
    }

    /* A third closure filling guard-misses both chained
       guards into the shared helper, a rebound captured
       closure likewise, and a closure calling a dynamic
       method and a dynamic method calling a direct leaf
       keep writeback and alias semantics exact. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_step(IMMUTABLE VALUE step: "
        "integer) RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "n, IMMUTABLE VALUE step () RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tBIND n + step TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_step\n"
        "PRIVATE FUNCTION run(IMMUTABLE VALUE f: Function() "
        "RETURNS IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE void:\n"
        "\tprint(f())\n"
        "\tprint(f())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\trun(make_step(1))\n"
        "\trun(make_step(10))\n"
        "\trun(make_step(100))\n"
        "END FUNCTION main\n",
        "1\n2\n10\n20\n100\n200\n");
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION twice(IMMUTABLE VALUE v: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN v * 2\n"
        "END FUNCTION twice\n"
        "IMPLEMENT Bump FOR Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN twice(SELF.n)\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump "
        "= NEW Counter(n: 0) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = c\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION CAPTURE MUTABLE VALUE c () RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tRETURN c.bump()\n"
        "\tEND\n"
        "\tprint(outer())\n"
        "\tprint(outer())\n"
        "\tprint(alias.bump())\n"
        "END FUNCTION main\n",
        "2\n4\n6\n");

    /* An error inside the inner closure reports the
       inner span and runs cleanup exactly as the VM. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION make_outer() RETURNS IMMUTABLE "
        "VALUE Function() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION CAPTURE MUTABLE VALUE n () RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN 10 / (n - 2)\n"
        "\tEND\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE "
        "VALUE inner () RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tRETURN inner()\n"
        "\tEND\n"
        "END FUNCTION make_outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() "
        "RETURNS IMMUTABLE VALUE integer = make_outer()\n"
        "\tprint(outer())\n"
        "\tprint(outer())\n"
        "END FUNCTION main\n",
        "division by zero");

    /* The recursion limit at the nested splice: 252
       recurse frames plus the outer and inner closures
       fit, one more recurse frame errors inside the
       inner call, spliced and guard-missed alike. */
    {
        static char source[16384];
        const char *depth_program =
            "PRIVATE FUNCTION recurse(IMMUTABLE VALUE n: "
            "integer, IMMUTABLE VALUE outer: Function() "
            "RETURNS IMMUTABLE VALUE integer) RETURNS "
            "IMMUTABLE VALUE integer:\n"
            "\tIF n LESS THAN OR EQUAL 0:\n"
            "\t\tRETURN outer()\n"
            "\tEND\n"
            "\tRETURN recurse(n - 1, outer)\n"
            "END FUNCTION recurse\n";
        snprintf(source, sizeof source,
                 "%s"
                 "PRIVATE FUNCTION make_outer() RETURNS "
                 "IMMUTABLE VALUE Function() RETURNS "
                 "IMMUTABLE VALUE integer:\n"
                 "\tIMMUTABLE VALUE VARIABLE inner: "
                 "Function() RETURNS IMMUTABLE VALUE "
                 "integer = make_counter()\n"
                 "\tRETURN ANONYMOUS FUNCTION CAPTURE "
                 "IMMUTABLE VALUE inner () RETURNS "
                 "IMMUTABLE VALUE integer:\n"
                 "\t\tRETURN inner()\n"
                 "\tEND\n"
                 "END FUNCTION make_outer\n"
                 "%s"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
                 "VALUE void:\n"
                 "\tprint(recurse(252, make_outer()))\n"
                 "END FUNCTION main\n",
                 COUNTER_FACTORY, depth_program);
        expect_matches_vm(source, "1\n");
        snprintf(source, sizeof source,
                 "%s"
                 "PRIVATE FUNCTION make_outer() RETURNS "
                 "IMMUTABLE VALUE Function() RETURNS "
                 "IMMUTABLE VALUE integer:\n"
                 "\tIMMUTABLE VALUE VARIABLE inner: "
                 "Function() RETURNS IMMUTABLE VALUE "
                 "integer = make_counter()\n"
                 "\tRETURN ANONYMOUS FUNCTION CAPTURE "
                 "IMMUTABLE VALUE inner () RETURNS "
                 "IMMUTABLE VALUE integer:\n"
                 "\t\tRETURN inner()\n"
                 "\tEND\n"
                 "END FUNCTION make_outer\n"
                 "%s"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
                 "VALUE void:\n"
                 "\tprint(recurse(253, make_outer()))\n"
                 "END FUNCTION main\n",
                 COUNTER_FACTORY, depth_program);
        expect_error_matches_vm(source, "recursion");
    }

    /* A self-recursive closure through a mutable capture:
       the candidate repeats to the nesting cap and the
       deepest call keeps the shared helper. */
    expect_matches_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE f: Function(IMMUTABLE "
        "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 0\n"
        "\tEND\n"
        "\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "f (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tIF n LESS THAN OR EQUAL 0:\n"
        "\t\t\tRETURN 0\n"
        "\t\tEND\n"
        "\t\tRETURN n + f(n - 1)\n"
        "\tEND TO f\n"
        "\tprint(f(100))\n"
        "END FUNCTION main\n",
        "5050\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
