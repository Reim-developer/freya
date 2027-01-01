#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a small leaf closure returned by a factory
   function and called in a hot loop paid the CALL_VALUE
   helper, a native frame, capture retain/release, and the
   RETURN helper on every iteration, because closure
   provenance only tracked MAKE_CLOSURE values stored in
   the caller's own locals. The factory shape is the
   canonical counter: the closure is created in another
   function, so the caller never sees the MAKE_CLOSURE.
   Provenance now also flows through direct calls: a
   callee whose RETURN carries a known closure names the
   candidate for the call result, transitively through
   factories returning factories and closures returning
   closures, and the existing run-time guard on the
   closure value decides splice or shared path, so a
   wrong candidate is a guard miss, never a wrong body.
   The compiled and call counts are the teeth: with the
   splice, only main and the two factory functions compile
   (the test threshold compiles each factory on its first
   call) and the loop makes no native call; without it,
   the counter closure also compiles on its own and each
   iteration enters a native frame. The allocation bound
   proves the hot loop allocates no heap object per call.
   A conditional factory returning two different
   closures, rebinding the closure variable, two closures
   sharing one captured cell, a captured REFERENCE
   aliasing the caller's variable, an escaping closure
   called out of a container, an error inside the
   factory closure with deferred cleanup order, and
   recursion through a factory closure all stay exact
   against the VM. */

static const char *HOT_SOURCE =
    "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE start: integer) "
    "RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
    "\tMUTABLE VALUE VARIABLE n: integer = start\n"
    "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND n + 1 TO n\n"
    "\t\tRETURN n\n"
    "\tEND\n"
    "END FUNCTION make_counter\n"
    "PRIVATE FUNCTION make_counter_twice() RETURNS IMMUTABLE VALUE "
    "Function() RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN make_counter(100)\n"
    "END FUNCTION make_counter_twice\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE counter: Function() RETURNS IMMUTABLE "
    "VALUE integer = make_counter(0)\n"
    "\tIMMUTABLE VALUE VARIABLE other: Function() RETURNS IMMUTABLE "
    "VALUE integer = make_counter_twice()\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + counter() + other() TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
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

void test_regression_257_factory_closure_inline(void) {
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
    /* Per trip i (0-based): counter returns i + 1 and other
       returns i + 101; the sum over 20000 trips is
       2 * (0 + ... + 19999) + 102 * 20000 = 402020000. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("402020000\n", hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.output, hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.diagnostics,
                             hot.diagnostics);
#if FREYA_JIT_SUPPORTED
    /* main and make_counter compile; make_counter_twice
       splices into main as a nested body and the counter
       closure splices at both call sites. */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        2, hot.stats.jit_compiled,
        "factory closures were not inlined into main");
    TEST_ASSERT_TRUE_MESSAGE(
        hot.stats.jit_calls < 10,
        "inlined factory closure calls still entered "
        "native frames");
    {
        char message[128];
        size_t delta = freya_runtime_total_allocations() -
                       allocations_before;
        snprintf(message, sizeof message,
                 "hot factory closure loop allocated per call: "
                 "%zu allocations over 20000 trips",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
    }
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
    (void)allocations_before;
#endif

    /* A factory that stores the closure in a local before
       returning it, and a closure whose body returns
       another closure that is then called in a loop: the
       provenance flows through the local and through the
       closure call result. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_counter() RETURNS IMMUTABLE VALUE "
        "Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE "
        "MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "\tRETURN bump\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION make_outer() RETURNS IMMUTABLE VALUE "
        "Function() RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 10\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND n + 1 TO n\n"
        "\t\t\tRETURN n\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION make_outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE counter: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_counter()\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_outer()()\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + counter() + inner() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "11100\n");

    /* A conditional factory returning two different
       closures: the candidate names one of them, the
       other guard-misses into the shared path with its
       own captures, and both stay exact. Rebinding the
       closure variable to a closure from another factory
       (and to a local literal) after the call site is
       known likewise guard-misses. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_step(IMMUTABLE VALUE big: boolean) "
        "RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIF big:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND n + 100 TO n\n"
        "\t\t\tRETURN n\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_step\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_step(TRUE)\n"
        "\tIMMUTABLE VALUE VARIABLE b: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_step(FALSE)\n"
        "\tMUTABLE VALUE VARIABLE step: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_step(FALSE)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tBIND total + a() + b() + step() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tBIND make_step(TRUE) TO step\n"
        "\tprint(step())\n"
        "\tprint(step())\n"
        "\tMUTABLE VALUE VARIABLE m: integer = 7\n"
        "\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE m () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND m * 2 TO m\n"
        "\t\tRETURN m\n"
        "\tEND TO step\n"
        "\tprint(step())\n"
        "\tprint(m)\n"
        "END FUNCTION main\n",
        "5610\n100\n200\n14\n14\n");

    /* Two closures from one factory sharing one captured
       mutable cell: writes through one are reads through
       the other, in VM order, whether the call splices
       or takes the shared path out of a structure field. */
    expect_matches_vm(
        "PRIVATE STRUCTURE CounterPair:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD bump: Function() RETURNS "
        "IMMUTABLE VALUE integer\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD read: Function() RETURNS "
        "IMMUTABLE VALUE integer\n"
        "END STRUCTURE CounterPair\n"
        "PRIVATE FUNCTION make_pair() RETURNS IMMUTABLE VALUE "
        "CounterPair:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tRETURN NEW CounterPair(bump: ANONYMOUS FUNCTION CAPTURE "
        "MUTABLE VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND, read: ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "() RETURNS IMMUTABLE VALUE integer THEN n)\n"
        "END FUNCTION make_pair\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: CounterPair = "
        "make_pair()\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tBIND total + pair.bump() + pair.read() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(pair.read())\n"
        "END FUNCTION main\n",
        "110\n10\n");

    /* A factory capturing a REFERENCE parameter: the
       closure aliases the caller's variable, so writes
       inside are visible outside and writes outside are
       visible inside, after the factory frame is gone. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_bump(MUTABLE REFERENCE target: "
        "integer) RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE "
        "target () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND target + 1 TO target\n"
        "\t\tRETURN target\n"
        "\tEND\n"
        "END FUNCTION make_bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 10\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_bump(n)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 5:\n"
        "\t\tprint(bump())\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(n)\n"
        "\tBIND n + 100 TO n\n"
        "\tprint(bump())\n"
        "END FUNCTION main\n",
        "11\n12\n13\n14\n15\n15\n116\n");

    /* An escaping factory closure stored in an array and
       called out of it keeps its captured cell; a closure
       created per loop iteration captures that iteration's
       variable, not a shared one. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE start: "
        "integer) RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = start\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counters: ARRAY OF Function() "
        "RETURNS IMMUTABLE VALUE integer = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tcounters.push(make_counter(i * 10))\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint((counters AT 0)())\n"
        "\tprint((counters AT 1)())\n"
        "\tprint((counters AT 2)())\n"
        "\tprint((counters AT 0)())\n"
        "\tMUTABLE VALUE VARIABLE readers: ARRAY OF Function() "
        "RETURNS IMMUTABLE VALUE integer = ARRAY END\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tMUTABLE VALUE VARIABLE cell: integer = i * 100\n"
        "\t\treaders.push(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE cell () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND cell + 1 TO cell\n"
        "\t\t\tRETURN cell\n"
        "\t\tEND)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint((readers AT 0)())\n"
        "\tprint((readers AT 1)())\n"
        "\tprint((readers AT 2)())\n"
        "\tprint((readers AT 0)())\n"
        "END FUNCTION main\n",
        "1\n11\n21\n2\n1\n101\n201\n2\n");

    /* An error inside a factory closure reports the
       callee span byte for byte as the VM does, after the
       capture mutation that preceded it, and deferred
       cleanup in the caller runs in VM order on the
       unwind. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION make_boom() RETURNS IMMUTABLE VALUE "
        "Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN 10 / (n - 1)\n"
        "\tEND\n"
        "END FUNCTION make_boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tIMMUTABLE VALUE VARIABLE boom: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_boom()\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tprint(boom())\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "division by zero");

    /* Recursion through a factory closure still stops at
       the shared depth limit with the VM diagnostic, and
       a factory that returns a closure from a recursive
       call terminates provenance resolution. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION make_dive() RETURNS IMMUTABLE VALUE "
        "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE dive: Function(IMMUTABLE VALUE "
        "integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE "
        "VALUE integer THEN n\n"
        "\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE dive "
        "(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE "
        "integer THEN dive(n + 1) TO dive\n"
        "\tRETURN dive\n"
        "END FUNCTION make_dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE dive: Function(IMMUTABLE VALUE "
        "integer) RETURNS IMMUTABLE VALUE integer = make_dive()\n"
        "\tprint(dive(0))\n"
        "END FUNCTION main\n",
        "recursion limit");
    expect_matches_vm(
        "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE depth: "
        "integer) RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tIF depth GREATER THAN 0:\n"
        "\t\tRETURN make_counter(depth - 1)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 40\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE counter: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_counter(3)\n"
        "\tprint(counter())\n"
        "\tprint(counter())\n"
        "END FUNCTION main\n",
        "41\n42\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
