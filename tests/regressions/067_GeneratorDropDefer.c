#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/gc.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: dropping a suspended generator never ran its
   deferred cleanups in the VM. Statement temporaries also
   lived until block exit, rooting a dropped generator (and
   any cycle through it) past its drop point. General JIT
   code queued the cycle finalizer but did not drain it
   before later helpers observed the program, so
   resurrection was invisible until shutdown on JIT
   platforms. Drop cleanups now run exactly once, in local
   declaration order, with first-failure-wins semantics,
   including through cycle collection and resurrection, and
   a started pending task dropped at the outermost block_on_task
   runs its cleanups as cancellation. */

static void check_both(const char *tag, const char *source,
                       int expected_status,
                       const char *expected_output,
                       const char *expected_error) {
    RunResult result = run_source(source);
    (void)tag;
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected_status, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected_output, result.output);
    if (expected_error != NULL) {
        TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                    expected_error));
    }
}

void test_regression_067_generator_drop_defer(void) {
    check_both(
        "067a",
        "PRIVATE GENERATOR FUNCTION inner() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"inner cleanup\")\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION inner\n"
        "PRIVATE GENERATOR FUNCTION outer() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"outer cleanup\")\n"
        "\tIMMUTABLE VALUE VARIABLE it: Iterator OF integer = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "\tYIELD 10\n"
        "\tYIELD 20\n"
        "END FUNCTION outer\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE void:\n"
        "\tDEFER print(\"work cleanup\")\n"
        "\tIMMUTABLE VALUE VARIABLE it: Iterator OF integer = inner()\n"
        "\tprint(it.take(1).sum())\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(outer().take(1).sum())\n"
        "\twork()\n"
        "\tprint(\"after\")\n"
        "END FUNCTION main\n",
        0,
        "1\ninner cleanup\nouter cleanup\n10\n"
        "1\ninner cleanup\nwork cleanup\nafter\n",
        NULL);

    check_both(
        "067b",
        "PRIVATE GENERATOR FUNCTION g() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(ARRAY 1 END AT 9)\n"
        "\tDEFER print(\"second\")\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "END FUNCTION main\n",
        1, "second\n", "array index 9 is out of bounds");

    check_both(
        "067c",
        "PRIVATE GENERATOR FUNCTION g() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER exit(7)\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(g().take(1).sum())\n"
        "\tprint(\"after\")\n"
        "END FUNCTION main\n",
        7, "", NULL);

    check_both(
        "067d",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tDEFER print(ARRAY 1 END AT 9)\n"
        "\tprint(ARRAY 1 END AT 8)\n"
        "END FUNCTION main\n",
        1, "", "array index 8 is out of bounds");

    /* The VM allocation interval scales with the live heap,
       which earlier regressions in this process inflate past
       any fixed churn count; a root threshold of 1 collects
       when the cycle becomes unreachable instead. The
       generated program collects at its allocation threshold
       during the churn. The churn loop also makes main
       eligible for eager general JIT compilation, so this
       case covers finalizer draining at JIT helper safepoints
       before len(saved) observes the resurrection. */
    {
        size_t previous = freya_gc_set_root_threshold(1);
        check_both(
        "067e",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Iterator OF integer = ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\tMUTABLE VALUE VARIABLE saved: ARRAY OF (Iterator OF integer) = ARRAY END\n"
        "\tIMMUTABLE VALUE VARIABLE make: Function() RETURNS IMMUTABLE VALUE Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE holder, MUTABLE VALUE saved () RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\t\tIMMUTABLE VALUE VARIABLE cycle: ARRAY OF (Iterator OF integer) = ARRAY holder END\n"
        "\t\tDEFER saved.push(cycle AT 0)\n"
        "\t\tYIELD len(cycle)\n"
        "\t\tYIELD 99\n"
        "\tEND\n"
        "\tBIND make() TO holder\n"
        "\tprint(holder.take(1).sum())\n"
        "\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x) TO holder\n"
        "\tMUTABLE VALUE VARIABLE sink: ARRAY OF (ARRAY OF integer) = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10000:\n"
        "\t\tsink.push(ARRAY i END)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(sink AT 9999 AT 0)\n"
        "\tprint(len(saved))\n"
        "\tIF len(saved) GREATER THAN 0:\n"
        "\t\tprint(saved AT 0.take(1).sum())\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "1\n9999\n1\n0\n", NULL);
        freya_gc_set_root_threshold(previous);
    }

    check_both(
        "067f",
        "PRIVATE GENERATOR FUNCTION g() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE it: Iterator OF integer = ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\tBIND g() TO it\n"
        "\tprint(it.take(1).sum())\n"
        "\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x) TO it\n"
        "\tprint(\"after assign\")\n"
        "\tMUTABLE VALUE VARIABLE jt: Iterator OF integer = ARRAY g() END AT 0\n"
        "\tprint(jt.take(1).sum())\n"
        "\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x) TO jt\n"
        "\tprint(\"after decl\")\n"
        "END FUNCTION main\n",
        0, "1\ncleanup\nafter assign\n"
           "1\ncleanup\nafter decl\n", NULL);

    check_both(
        "067g",
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION work() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tDEFER print(\"task cleanup\")\n"
        "\tAWAIT asynchronous::sleep(1000)\n"
        "\tprint(\"work done\")\n"
        "END FUNCTION work\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF void = spawn_task(work())\n"
        "\tdetach_task(task)\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "\tprint(\"after\")\n"
        "END FUNCTION main\n",
        0, "main done\ntask cleanup\nafter\n", NULL);
}
