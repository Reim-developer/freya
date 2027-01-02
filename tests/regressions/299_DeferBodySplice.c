#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a body carrying DEFER paid the interpreter
   for the whole body, and a hot callee, factory, or
   callback carrying one paid a native frame per trip
   even where every other part of the body spliced,
   because DEFER_PUSH named a watermark in the callee
   frame and the general path declined the instruction.
   The watermark now rebases into the inline locals and
   the shared defer record names the segment bound and
   the operand base of the registering segment, so a
   synchronous defer body compiles and splices with the
   cleanup order of the frame it replaced: watermark
   locals release in reverse order before each cleanup,
   finalizers drain between releases, cleanups run last
   registered first on normal, return, break, continue,
   and error paths, a cleanup failure or exit still runs
   the remaining cleanups, and the first failure wins
   byte for byte as on the VM. A single deferred cleanup
   in a transformed chunk also splices its body at the
   DEFER_RUN site: the generated sequence releases the
   watermark locals, discards the record into a scratch
   local, and calls the closure through the guarded
   splice, so the cleanup pays no frame either; a guard
   miss or a cleanup past the splice budget keeps the
   segment record run at the exact operand depth. The
   native call counts are the teeth: the hot defer
   callee, caller, factory, and callback loops entered a
   native frame per trip before and enter none after.
   Multiple cleanups, a cleanup registering its own, a
   method self writeback, a map callback, generator and
   asynchronous cleanups, a synchronous defer callee
   called from each, recursion to the shared depth
   limit, an on-stack replacement transfer with a cleanup
   registered before the loop, and a nested dynamic
   splice whose cleanup plan falls back to the segment
   run all stay exact against the VM. */

#define RES_CLOSE                                              \
    "PRIVATE STRUCTURE Res:\n"                                 \
    "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"                \
    "END STRUCTURE Res\n"                                      \
    "IMPLEMENT Res:\n"                                         \
    "\tPUBLIC FUNCTION close(MUTABLE VALUE SELF: Res) "        \
    "RETURNS IMMUTABLE VALUE void:\n"                          \
    "\t\tBIND SELF.n + 1 TO SELF.n\n"                          \
    "\tEND FUNCTION close\n"                                   \
    "END IMPLEMENT Res\n"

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
                                    const char *expected,
                                    const char *needle) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics, needle), jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static void expect_status_matches_vm(const char *source,
                                     int status,
                                     const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(status, jit.status);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static void expect_hot(const char *label, const char *source,
                       const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    char message[128];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    snprintf(message, sizeof message,
             "%s: hot loop still entered native frames: "
             "%zu calls over 20000 trips",
             label, jit.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 10,
                             message);
#else
    (void)label;
    (void)message;
#endif
}

void test_regression_299_defer_body_splice(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Per trip i the callee returns i + 1 before its
       cleanup increments the resource; the sum over
       20000 trips is 200010000. The caller keeps a
       resource local, so it compiles on the general
       path: only main compiles, and the callee and its
       cleanup splice into it. The caller loop registers
       the same cleanup in main itself. */
    expect_hot(
        "defer callee",
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
        "\tRETURN r.n + 1\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE seed: Res = NEW Res(n: 7)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + work(i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(seed.n)\n"
        "END FUNCTION main\n",
        "200010000\n7\n");
    expect_hot(
        "defer in caller",
        RES_CLOSE
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: i)\n"
        "\t\tDEFER r.close()\n"
        "\t\tBIND total + r.n + 1 TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "200010000\n");

    /* The factory cleanup increments the captured
       resource before the returned closure reads it, so
       each trip contributes i + 1. The callback cleanup
       increments the captured seed after each call, so
       trip i contributes i + (7 + i) and the seed ends
       at 20007. */
    expect_hot(
        "factory defer",
        RES_CLOSE
        "PRIVATE FUNCTION make(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "r () RETURNS IMMUTABLE VALUE integer THEN r.n\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE f: Function() "
        "RETURNS IMMUTABLE VALUE integer = make(i)\n"
        "\t\tBIND total + f() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "200010000\n");
    expect_hot(
        "callback defer",
        RES_CLOSE
        "PRIVATE FUNCTION apply(IMMUTABLE VALUE cb: "
        "Function(IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE integer, IMMUTABLE VALUE x: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN cb(x)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE seed: Res = NEW Res(n: 7)\n"
        "\tIMMUTABLE VALUE VARIABLE cb: "
        "Function(IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION "
        "CAPTURE MUTABLE VALUE seed (IMMUTABLE VALUE x: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tDEFER seed.close()\n"
        "\t\tRETURN x + seed.n\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + apply(cb, i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(seed.n)\n"
        "END FUNCTION main\n",
        "400120000\n20007\n");

    /* A nested dynamic splice whose cleanup body falls
       back to the segment record run keeps the exact
       operand depth at the run: the result below the
       cleanup and the loop total above it survive. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Inner\n"
        "IMPLEMENT Bump FOR Inner:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Bump FOR Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tDEFER print(\"outer {SELF.n} "
        "{SELF.inner.get()}\")\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 1000 + SELF.inner.get()\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Outer\n"
        "PRIVATE FUNCTION run(MUTABLE VALUE item: SHARED "
        "DYNAMIC Bump, IMMUTABLE VALUE count: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN count:\n"
        "\t\tBIND total + item.bump() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
        "Bump = NEW Outer(n: 0, inner: NEW Inner(n: 0) AS "
        "SHARED DYNAMIC Bump) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = item\n"
        "\tDEFER print(\"main {alias.get()}\")\n"
        "\tprint(run(item, 5))\n"
        "\tprint(alias.get())\n"
        "END FUNCTION main\n",
        "outer 1 1\n"
        "outer 3 2\n"
        "outer 6 3\n"
        "outer 10 4\n"
        "outer 15 5\n"
        "35\n"
        "15005\n"
        "main 15005\n");

    /* Multiple cleanups interleave with the locals
       declared between them: the newest generator drops
       before the newest cleanup, and the oldest before
       the oldest cleanup. A single cleanup releases the
       same locals in reverse order before it runs. */
    expect_matches_vm(
        "PRIVATE GENERATOR FUNCTION tagged(IMMUTABLE VALUE "
        "name: string) RETURNS IMMUTABLE VALUE Iterator OF "
        "integer:\n"
        "\tDEFER print(\"cleanup \" + name)\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION tagged\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tDEFER print(\"outer 1\")\n"
        "\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer "
        "= tagged(\"a\")\n"
        "\tDEFER print(\"outer 2\")\n"
        "\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer "
        "= tagged(\"b\")\n"
        "\tprint(a.take(1).sum() + b.take(1).sum())\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION single() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tDEFER print(\"single cleanup\")\n"
        "\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer "
        "= tagged(\"a\")\n"
        "\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer "
        "= tagged(\"b\")\n"
        "\tprint(a.take(1).sum() + b.take(1).sum())\n"
        "\tRETURN 8\n"
        "END FUNCTION single\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(work())\n"
        "\tprint(single())\n"
        "END FUNCTION main\n",
        "2\ncleanup b\nouter 2\ncleanup a\nouter 1\n7\n"
        "2\ncleanup b\ncleanup a\nsingle cleanup\n8\n");

    /* USING, a loop cleanup on continue and break, and
       a conditional cleanup at its block exit. */
    expect_matches_vm(
        "PRIVATE STRUCTURE Res:\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "END STRUCTURE Res\n"
        "IMPLEMENT Res:\n"
        "\tPUBLIC FUNCTION close(MUTABLE VALUE SELF: Res) "
        "RETURNS IMMUTABLE VALUE void:\n"
        "\t\tprint(\"close \" + SELF.name)\n"
        "\tEND FUNCTION close\n"
        "END IMPLEMENT Res\n"
        "PRIVATE FUNCTION work(IMMUTABLE VALUE flag: "
        "boolean) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF flag:\n"
        "\t\tDEFER print(\"conditional\")\n"
        "\t\tprint(\"inside\")\n"
        "\tEND\n"
        "\tprint(\"after\")\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"main cleanup\")\n"
        "\tUSING MUTABLE VALUE r: Res = NEW Res(name: "
        "\"a\"):\n"
        "\t\tprint(\"using\")\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 5:\n"
        "\t\tDEFER print(\"loop {i}\")\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tIF i EQUAL 2:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\t\tIF i EQUAL 4:\n"
        "\t\t\tBREAK\n"
        "\t\tEND\n"
        "\t\tprint(\"body {i}\")\n"
        "\tEND\n"
        "\tprint(work(TRUE))\n"
        "\tprint(work(FALSE))\n"
        "END FUNCTION main\n",
        "using\nclose a\n"
        "body 1\nloop 1\nloop 2\nbody 3\nloop 3\nloop 4\n"
        "inside\nconditional\nafter\n7\n"
        "after\n7\n"
        "main cleanup\n");

    /* A method cleanup reads the mutated self cell and
       the writeback still lands; a map callback cleanup
       runs for a present receiver and not an absent one;
       a returned resource value is the copy evaluated
       before its cleanup increments the captured cell. */
    expect_matches_vm(
        RES_CLOSE
        "PRIVATE CLASS Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tDEFER print(\"box {SELF.n}\")\n"
        "\t\tBIND SELF.n + 10 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION make(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE Res:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
        "\tRETURN r\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE box: Box = NEW Box(1)\n"
        "\tprint(box.bump())\n"
        "\tprint(box.bump())\n"
        "\tprint(box.n)\n"
        "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF integer "
        "= Some(41)\n"
        "\tprint(opt.map(ANONYMOUS FUNCTION (IMMUTABLE "
        "VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tDEFER print(\"map cleanup {x}\")\n"
        "\t\tRETURN x + 1\n"
        "\tEND).value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE absent: Maybe OF "
        "integer = None\n"
        "\tprint(absent.map(ANONYMOUS FUNCTION (IMMUTABLE "
        "VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tDEFER print(\"absent cleanup\")\n"
        "\t\tRETURN x + 1\n"
        "\tEND).value_or(0))\n"
        "\tprint(make(40).n)\n"
        "END FUNCTION main\n",
        "box 11\n11\nbox 21\n21\n21\n"
        "map cleanup 41\n42\n0\n40\n");

    /* A cleanup registering its own cleanups, and a
       reference capture shared with the returned
       closure. */
    expect_matches_vm(
        "PRIVATE FUNCTION clean() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"clean a\")\n"
        "\tDEFER print(\"clean b\")\n"
        "\tprint(\"clean\")\n"
        "END FUNCTION clean\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tDEFER clean()\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION make_bump(MUTABLE REFERENCE "
        "target: integer) RETURNS IMMUTABLE VALUE "
        "Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER print(\"factory {target}\")\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "REFERENCE target () RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tBIND target + 1 TO target\n"
        "\t\tRETURN target\n"
        "\tEND\n"
        "END FUNCTION make_bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(work())\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 10\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() "
        "RETURNS IMMUTABLE VALUE integer = make_bump(n)\n"
        "\tprint(bump())\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "clean\nclean b\nclean a\n7\n"
        "factory 10\n11\n11\n");

    /* Error paths: the inner cleanup and the outer
       cleanup run under the original diagnostic; a
       cleanup error on the normal path propagates after
       the outer cleanup; a cleanup error during unwind
       is suppressed under the body error. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER print(\"inner cleanup\")\n"
        "\tRETURN 10 / n\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"outer cleanup\")\n"
        "\tprint(work(2))\n"
        "\tprint(work(0))\n"
        "END FUNCTION main\n",
        "inner cleanup\n5\ninner cleanup\nouter cleanup\n",
        "division by zero");
    expect_error_matches_vm(
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tDEFER print(1 / 0)\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"outer cleanup\")\n"
        "\tprint(work())\n"
        "END FUNCTION main\n",
        "outer cleanup\n", "division by zero");
    expect_error_matches_vm(
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(ARRAY 1 END AT 9)\n"
        "\tprint(ARRAY 1 END AT 8)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"outer cleanup\")\n"
        "\twork()\n"
        "END FUNCTION main\n",
        "outer cleanup\n",
        "array index 8 is out of bounds");

    /* A finalizer failure while the watermark locals
       release still runs the deferred cleanup under it. */
    expect_error_matches_vm(
        "PRIVATE GENERATOR FUNCTION tagged() RETURNS "
        "IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(ARRAY 1 END AT 9)\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION tagged\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tDEFER print(\"deferred cleanup\")\n"
        "\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer "
        "= tagged()\n"
        "\tprint(a.take(1).sum())\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(work())\n"
        "END FUNCTION main\n",
        "1\ndeferred cleanup\n",
        "array index 9 is out of bounds");

    /* Exit in a cleanup and exit in the body both run
       the remaining cleanups and keep the first status. */
    expect_status_matches_vm(
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tDEFER exit(7)\n"
        "\tRETURN 1\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"outer cleanup\")\n"
        "\tprint(work())\n"
        "END FUNCTION main\n",
        7, "outer cleanup\n");
    expect_status_matches_vm(
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"inner cleanup\")\n"
        "\texit(3)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"outer cleanup\")\n"
        "\twork()\n"
        "END FUNCTION main\n",
        3, "inner cleanup\nouter cleanup\n");

    /* Recursion through a defer body unwinds in frame
       order, and unbounded recursion stops at the shared
       depth limit with the VM diagnostic. */
    expect_matches_vm(
        "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER print(\"cleanup {n}\")\n"
        "\tIF n LESS THAN 3:\n"
        "\t\tRETURN dive(n + 1)\n"
        "\tEND\n"
        "\tRETURN n\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(dive(0))\n"
        "END FUNCTION main\n",
        "cleanup 3\ncleanup 2\ncleanup 1\ncleanup 0\n3\n");
    expect_error_matches_vm(
        "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER len(\"x\")\n"
        "\tRETURN dive(n + 1)\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(dive(0))\n"
        "END FUNCTION main\n",
        "", "recursion limit");

    /* Generator and asynchronous cleanups keep their
       suspended-frame order, and a synchronous defer
       callee called from each runs before it returns. */
    expect_matches_vm(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tDEFER print(\"work cleanup\")\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE GENERATOR FUNCTION gen() RETURNS "
        "IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"generator cleanup\")\n"
        "\tYIELD work()\n"
        "\tYIELD 2\n"
        "END FUNCTION gen\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS "
        "IMMUTABLE VALUE Future OF integer:\n"
        "\tDEFER print(\"async cleanup\")\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tRETURN work()\n"
        "END FUNCTION slow\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(gen().take(1).sum())\n"
        "\tprint(block_on_task(slow()))\n"
        "END FUNCTION main\n",
        "work cleanup\ngenerator cleanup\n7\n"
        "work cleanup\nasync cleanup\n7\n");

    /* On-stack replacement: a cleanup registered before
       the loop rebases into the transferred frame and
       runs after it, while the loop cleanup runs each
       trip inside native code. */
    {
        RunResult jit = run_source_options(
            RES_CLOSE
            "PRIVATE FUNCTION run() RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tDEFER print(\"run cleanup\")\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: "
            "i)\n"
            "\t\tDEFER r.close()\n"
            "\t\tBIND total + r.n + 1 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(run())\n"
            "END FUNCTION main\n",
            1, 32);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "run cleanup\n200010000\n", jit.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(
            jit.stats.jit_calls >= 1,
            "defer loop did not transfer to native code");
#endif
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
