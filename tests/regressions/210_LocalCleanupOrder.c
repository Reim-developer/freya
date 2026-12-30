#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: local cleanup order differed between the VM
   and the general JIT, and on runtime-error unwind in both.
   Scope, return, break, and continue exits release locals
   newest first, so two suspended generators held by locals
   a then b must run their deferred cleanups b then a. The
   VM drained each generator-drop finalizer as its local
   released, but generated code queued both finalizers and
   drained them at the next helper: the first cleanup's own
   helper entry drained the second finalizer nested inside
   it, printing a before b. Error unwind queued both in
   both engines and nested the same way. Finalizers now
   drain in queue order without nesting a finalizer that
   was queued before the running cleanup started, while a
   generator dropped inside a cleanup still drains before
   that cleanup's next statement observes the program.
   Frame-buffer, generator, async, inline-splice, and
   container releases all enqueue in reverse declaration
   or construction order, matching the compiler's scope
   releases and the documented generator-drop order:
   last-registered cleanup first, interleaved with local
   release as an ordinary block exit. */

static void expect_both(const char *source, int status,
                        const char *output) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "cleanup order program did not compile");
#endif
}

#define TAGGED                                                 \
    "PRIVATE GENERATOR FUNCTION tagged(IMMUTABLE VALUE name: string) "         \
    "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"                            \
    "\tDEFER print(\"cleanup \" + name)\n"                      \
    "\tYIELD 1\n"                                              \
    "\tYIELD 2\n"                                              \
    "END FUNCTION tagged\n"

void test_regression_210_local_cleanup_order(void) {
    /* Scope, return, break, and continue exits in a hot
       loop: every iteration releases b before a. */
    expect_both(
        TAGGED
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer = tagged(\"a\")\n"
        "\t\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer = tagged(\"b\")\n"
        "\t\tprint(a.take(1).sum() + b.take(1).sum())\n"
        "\tEND\n"
        "\tprint(\"after scope\")\n"
        "\tIMMUTABLE VALUE VARIABLE c: Iterator OF integer = tagged(\"c\")\n"
        "\tIMMUTABLE VALUE VARIABLE d: Iterator OF integer = tagged(\"d\")\n"
        "\tprint(c.take(1).sum() + d.take(1).sum())\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tprint(work())\n"
        "\t\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer = tagged(\"a\")\n"
        "\t\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer = tagged(\"b\")\n"
        "\t\tprint(a.take(1).sum() + b.take(1).sum())\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tIF i LESS THAN 3:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        0,
        "2\ncleanup b\ncleanup a\nafter scope\n"
        "2\ncleanup d\ncleanup c\n7\n"
        "2\ncleanup b\ncleanup a\n"
        "2\ncleanup b\ncleanup a\nafter scope\n"
        "2\ncleanup d\ncleanup c\n7\n"
        "2\ncleanup b\ncleanup a\n"
        "2\ncleanup b\ncleanup a\nafter scope\n"
        "2\ncleanup d\ncleanup c\n7\n"
        "2\ncleanup b\ncleanup a\ndone\n");

    /* Runtime-error unwind through a frame holding two
       suspended generators: b cleans up before a, and the
       original error still propagates. */
    expect_both(
        TAGGED
        "PRIVATE FUNCTION work(IMMUTABLE VALUE fail: boolean) RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer = tagged(\"a\")\n"
        "\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer = tagged(\"b\")\n"
        "\tprint(a.take(1).sum() + b.take(1).sum())\n"
        "\tIF fail:\n"
        "\t\tprint(ARRAY 1 END AT 9)\n"
        "\tEND\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\twork(FALSE)\n"
        "\twork(FALSE)\n"
        "\tprint(\"hot done\")\n"
        "\twork(TRUE)\n"
        "END FUNCTION main\n",
        1,
        "2\ncleanup b\ncleanup a\n"
        "2\ncleanup b\ncleanup a\nhot done\n"
        "2\ncleanup b\ncleanup a\n");

    /* A dropped suspended generator interleaves its
       cleanups with local release exactly as a block exit,
       and a generator failing after a yield does the same
       on the pull that resumes it. */
    expect_both(
        TAGGED
        "PRIVATE GENERATOR FUNCTION outer(IMMUTABLE VALUE fail: boolean) "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"outer defer 1\")\n"
        "\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer = tagged(\"a\")\n"
        "\tDEFER print(\"outer defer 2\")\n"
        "\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer = tagged(\"b\")\n"
        "\tprint(a.take(1).sum() + b.take(1).sum())\n"
        "\tYIELD 10\n"
        "\tIF fail:\n"
        "\t\tprint(ARRAY 1 END AT 9)\n"
        "\tEND\n"
        "\tYIELD 20\n"
        "END FUNCTION outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(outer(FALSE).take(1).sum())\n"
        "\tprint(\"after drop\")\n"
        "\tprint(outer(TRUE).take(2).sum())\n"
        "END FUNCTION main\n",
        1,
        "2\ncleanup b\nouter defer 2\ncleanup a\n"
        "outer defer 1\n10\nafter drop\n"
        "2\ncleanup b\nouter defer 2\ncleanup a\n"
        "outer defer 1\n");

    /* Containers release their contents in reverse
       construction order: array elements, structure
       fields, and tuple elements alike. */
    expect_both(
        TAGGED
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD first: Iterator OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD second: Iterator OF integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF (Iterator OF integer) = "
        "ARRAY tagged(\"a\"), tagged(\"b\") END\n"
        "\tprint(xs AT 0.take(1).sum() + "
        "xs AT 1.take(1).sum())\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\twork()\n"
        "\twork()\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE pair: Holder = NEW Holder("
        "first: tagged(\"a\"), second: tagged(\"b\"))\n"
        "\t\tprint(pair.first.take(1).sum() + "
        "pair.second.take(1).sum())\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE both: (Iterator OF integer, "
        "Iterator OF integer) = (tagged(\"a\"), tagged(\"b\"))\n"
        "\t\tprint(both.0.take(1).sum() + "
        "both.1.take(1).sum())\n"
        "\tEND\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        0,
        "2\ncleanup b\ncleanup a\n"
        "2\ncleanup b\ncleanup a\n"
        "2\ncleanup b\ncleanup a\n"
        "2\ncleanup b\ncleanup a\ndone\n");

    /* A generator dropped inside a cleanup drains before
       that cleanup's next statement, without pulling an
       earlier-queued finalizer inside it: b was queued
       before a, so b finishes first, then a's cleanup
       drops inner and observes its cleanup immediately. */
    expect_both(
        TAGGED
        "PRIVATE FUNCTION clean() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"clean start\")\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE inner: Iterator OF integer = "
        "tagged(\"inner\")\n"
        "\t\tprint(inner.take(1).sum())\n"
        "\tEND\n"
        "\tprint(\"clean end\")\n"
        "END FUNCTION clean\n"
        "PRIVATE GENERATOR FUNCTION outer() "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER clean()\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION outer\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer = outer()\n"
        "\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer = tagged(\"b\")\n"
        "\tprint(a.take(1).sum() + b.take(1).sum())\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\twork()\n"
        "\twork()\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        0,
        "2\ncleanup b\nclean start\n1\ncleanup inner\n"
        "clean end\n"
        "2\ncleanup b\nclean start\n1\ncleanup inner\n"
        "clean end\ndone\n");
}
