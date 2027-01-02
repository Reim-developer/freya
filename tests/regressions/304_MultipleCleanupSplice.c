#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a chunk registering more than one deferred
   cleanup kept every cleanup on the segment record run,
   so a hot callee, caller loop, factory, or callback with
   two or more cleanups entered a native frame per cleanup
   per trip even where a single cleanup spliced at its
   DEFER_RUN site. The transform now proves the abstract
   defer stack at each run site and splices the eligible
   cleanups it pops, last registered first, each through
   the guarded closure splice after its watermark locals
   release and its record discard, with the preserved
   return operand held in a scratch local across the
   batch. A cleanup past the splice budget or the plan
   bound keeps the segment record run for the rest of the
   batch at the exact operand depth, and a cleanup error
   or exit leaves the remaining records for the frame
   error unwind, which runs them suppressed under the
   first outcome exactly as the VM batch does. The native
   call counts are the teeth: the hot multiple-cleanup
   loops entered a native frame per cleanup per trip
   before and enter none after. Nested scopes, USING, a
   cleanup registering its own cleanups, method
   writeback, map callbacks, generator and asynchronous
   callers, recursion, on-stack replacement, and the
   normal, return, break, continue, propagation, error,
   and exit paths all stay exact against the VM. */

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

#define NAMED_RES                                              \
    "PRIVATE STRUCTURE Res:\n"                                 \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "END STRUCTURE Res\n"                                      \
    "IMPLEMENT Res:\n"                                         \
    "\tPUBLIC FUNCTION close(MUTABLE VALUE SELF: Res) "        \
    "RETURNS IMMUTABLE VALUE void:\n"                          \
    "\t\tprint(\"close \" + SELF.name)\n"                      \
    "\tEND FUNCTION close\n"                                   \
    "\tPUBLIC FUNCTION close_err(MUTABLE VALUE SELF: Res) "    \
    "RETURNS IMMUTABLE VALUE void:\n"                          \
    "\t\tprint(1 / 0)\n"                                       \
    "\tEND FUNCTION close_err\n"                               \
    "\tPUBLIC FUNCTION close_exit(MUTABLE VALUE SELF: Res) "   \
    "RETURNS IMMUTABLE VALUE void:\n"                          \
    "\t\texit(7)\n"                                            \
    "\tEND FUNCTION close_exit\n"                               \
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

void test_regression_304_multiple_cleanup_splice(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Per trip i the callee returns i + 1 before its two
       cleanups increment the resource; the sum over 20000
       trips is 200010000. The caller keeps a resource
       local, so it compiles on the general path: only main
       compiles, and the callee and both cleanups splice
       into it. Three and four cleanups splice the same
       way, and the caller loop registers two cleanups in
       main itself each trip. */
    expect_hot(
        "two-cleanup callee",
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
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
        "four-cleanup callee",
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
        "\tDEFER r.close()\n"
        "\tDEFER r.close()\n"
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
        "two cleanups in caller",
        RES_CLOSE
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: i)\n"
        "\t\tDEFER r.close()\n"
        "\t\tDEFER r.close()\n"
        "\t\tBIND total + r.n + 1 TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "200010000\n");
    /* An outer cleanup plus two cleanups in a nested block
       with locals declared between them: the block run
       pops the inner pair and the return run pops the
       outer one, and all three splice. Per trip the block
       adds 3i to the resource before the return, so the
       sum is 4 * 199990000 + 20000. */
    expect_hot(
        "nested-scope cleanups",
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
        "\tIF x GREATER THAN 0:\n"
        "\t\tMUTABLE VALUE VARIABLE a: Res = NEW Res(n: x)\n"
        "\t\tDEFER a.close()\n"
        "\t\tMUTABLE VALUE VARIABLE b: Res = NEW Res(n: x)\n"
        "\t\tDEFER b.close()\n"
        "\t\tBIND r.n + a.n + b.n TO r.n\n"
        "\tEND\n"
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
        "599990000\n7\n");
    /* The factory cleanups increment the captured resource
       before the returned closure reads it, so each trip
       contributes i + 2; the preserved closure operand
       keeps that batch on the segment record run, exact
       against the VM. The callback cleanups increment
       the captured seed after each call, so trip i
       contributes i + (7 + 2i) and the seed ends at
       40007. */
    expect_matches_vm(
        RES_CLOSE
        "PRIVATE FUNCTION make(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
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
        "200030000\n");
    expect_hot(
        "callback two cleanups",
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
        "600110000\n40007\n");

    /* Three cleanups interleave with the generator locals
       declared between them: the newest generator drops
       before the newest cleanup, and so on down to the
       oldest. A conditional cleanup splices on the branch
       that registers it and not on the other, and USING
       with a cleanup inside its block runs the inner
       cleanup before the resource close. */
    expect_matches_vm(
        NAMED_RES
        "PRIVATE GENERATOR FUNCTION tagged(IMMUTABLE VALUE "
        "name: string) RETURNS IMMUTABLE VALUE Iterator OF "
        "integer:\n"
        "\tDEFER print(\"cleanup \" + name)\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION tagged\n"
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tMUTABLE VALUE VARIABLE r1: Res = NEW Res(name: "
        "\"one\")\n"
        "\tDEFER r1.close()\n"
        "\tIMMUTABLE VALUE VARIABLE a: Iterator OF integer "
        "= tagged(\"a\")\n"
        "\tprint(a.take(1).sum())\n"
        "\tMUTABLE VALUE VARIABLE r2: Res = NEW Res(name: "
        "\"two\")\n"
        "\tDEFER r2.close()\n"
        "\tIMMUTABLE VALUE VARIABLE b: Iterator OF integer "
        "= tagged(\"b\")\n"
        "\tprint(b.take(1).sum())\n"
        "\tMUTABLE VALUE VARIABLE r3: Res = NEW Res(name: "
        "\"three\")\n"
        "\tDEFER r3.close()\n"
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION pick(IMMUTABLE VALUE flag: "
        "boolean) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"outer\")\n"
        "\tDEFER r.close()\n"
        "\tIF flag:\n"
        "\t\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"inner\")\n"
        "\t\tDEFER s.close()\n"
        "\t\tprint(\"inside\")\n"
        "\tEND\n"
        "\tprint(\"after\")\n"
        "\tRETURN 8\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(work())\n"
        "\tprint(pick(TRUE))\n"
        "\tprint(pick(FALSE))\n"
        "\tUSING MUTABLE VALUE u: Res = NEW Res(name: "
        "\"using\"):\n"
        "\t\tMUTABLE VALUE VARIABLE v: Res = NEW Res(name: "
        "\"inner\")\n"
        "\t\tDEFER v.close()\n"
        "\t\tprint(\"using body\")\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "1\n1\nclose three\ncleanup b\nclose two\n"
        "cleanup a\nclose one\n7\n"
        "inside\nclose inner\nafter\nclose outer\n8\n"
        "after\nclose outer\n8\n"
        "using body\nclose inner\nclose using\n");

    /* Break and continue run both loop cleanups, the
       propagation early return runs both cleanups with
       the failure value preserved, and a cleanup
       registering its own two cleanups nests inside the
       outer pair. */
    expect_matches_vm(
        NAMED_RES
        "PRIVATE FUNCTION clean() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: Res = NEW Res(name: "
        "\"clean a\")\n"
        "\tDEFER a.close()\n"
        "\tMUTABLE VALUE VARIABLE b: Res = NEW Res(name: "
        "\"clean b\")\n"
        "\tDEFER b.close()\n"
        "\tprint(\"clean\")\n"
        "END FUNCTION clean\n"
        "PRIVATE FUNCTION parse(IMMUTABLE VALUE text: "
        "string) RETURNS IMMUTABLE VALUE Result OF integer "
        "AND string:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"parse\")\n"
        "\tDEFER r.close()\n"
        "\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"parse inner\")\n"
        "\tDEFER s.close()\n"
        "\tIMMUTABLE VALUE VARIABLE value: integer = "
        "text.parse_integer() OTHERWISE ERROR\n"
        "\tRETURN Success(value)\n"
        "END FUNCTION parse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 5:\n"
        "\t\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"loop {i}\")\n"
        "\t\tDEFER r.close()\n"
        "\t\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"loop inner {i}\")\n"
        "\t\tDEFER s.close()\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tIF i EQUAL 2:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\t\tIF i EQUAL 4:\n"
        "\t\t\tBREAK\n"
        "\t\tEND\n"
        "\t\tprint(\"body {i}\")\n"
        "\tEND\n"
        "\tprint(parse(\"41\").value_or(-1))\n"
        "\tprint(parse(\"x\").value_or(-1))\n"
        "\tDEFER clean()\n"
        "\tMUTABLE VALUE VARIABLE t: Res = NEW Res(name: "
        "\"main\")\n"
        "\tDEFER t.close()\n"
        "\tprint(\"main body\")\n"
        "END FUNCTION main\n",
        "body 1\nclose loop inner 0\nclose loop 0\n"
        "close loop inner 1\nclose loop 1\n"
        "body 3\nclose loop inner 2\nclose loop 2\n"
        "close loop inner 3\nclose loop 3\n"
        "close parse inner\nclose parse\n41\n"
        "close parse inner\nclose parse\n-1\n"
        "main body\nclose main\nclean\nclose clean b\n"
        "close clean a\n");

    /* Error paths: a body error runs both cleanups
       suppressed under the original diagnostic; the
       newest cleanup failing on the normal path still
       runs the older cleanup and the outer cleanup; a
       cleanup failure
       during unwind never replaces the body error. */
    expect_error_matches_vm(
        NAMED_RES
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"inner\")\n"
        "\tDEFER r.close()\n"
        "\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"inner two\")\n"
        "\tDEFER s.close()\n"
        "\tRETURN 10 / n\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE t: Res = NEW Res(name: "
        "\"outer\")\n"
        "\tDEFER t.close()\n"
        "\tprint(work(2))\n"
        "\tprint(work(0))\n"
        "END FUNCTION main\n",
        "close inner two\nclose inner\n5\n"
        "close inner two\nclose inner\nclose outer\n",
        "division by zero");
    expect_error_matches_vm(
        NAMED_RES
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"inner\")\n"
        "\tDEFER r.close()\n"
        "\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"inner two\")\n"
        "\tDEFER s.close_err()\n"
        "\tprint(ARRAY 1 END AT 8)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE t: Res = NEW Res(name: "
        "\"outer\")\n"
        "\tDEFER t.close()\n"
        "\twork()\n"
        "END FUNCTION main\n",
        "close inner\nclose outer\n",
        "array index 8 is out of bounds");

    /* Exit in the newest cleanup still runs the older
       cleanup and the outer cleanup and keeps the first
       status; exit in the body runs both cleanups. */
    expect_status_matches_vm(
        NAMED_RES
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"inner\")\n"
        "\tDEFER r.close()\n"
        "\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"inner two\")\n"
        "\tDEFER s.close_exit()\n"
        "\tRETURN 1\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE t: Res = NEW Res(name: "
        "\"outer\")\n"
        "\tDEFER t.close()\n"
        "\tprint(work())\n"
        "END FUNCTION main\n",
        7, "close inner\nclose outer\n");
    expect_status_matches_vm(
        NAMED_RES
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"inner\")\n"
        "\tDEFER r.close()\n"
        "\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"inner two\")\n"
        "\tDEFER s.close()\n"
        "\texit(3)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE t: Res = NEW Res(name: "
        "\"outer\")\n"
        "\tDEFER t.close()\n"
        "\twork()\n"
        "END FUNCTION main\n",
        3, "close inner two\nclose inner\nclose outer\n");

    /* A method cleanup pair reads the mutated self cell
       and the writeback still lands; a map callback with
       two cleanups runs them for a present receiver and
       not an absent one; a synchronous two-cleanup callee
       called from a generator and an asynchronous
       function runs its cleanups before it returns. */
    expect_matches_vm(
        NAMED_RES
        "PRIVATE CLASS Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"box {SELF.n}\")\n"
        "\t\tDEFER r.close()\n"
        "\t\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"box two {SELF.n}\")\n"
        "\t\tDEFER s.close()\n"
        "\t\tBIND SELF.n + 10 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END CLASS Box\n"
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
        "\t\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"map {x}\")\n"
        "\t\tDEFER r.close()\n"
        "\t\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"map two {x}\")\n"
        "\t\tDEFER s.close()\n"
        "\t\tRETURN x + 1\n"
        "\tEND).value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE absent: Maybe OF "
        "integer = None\n"
        "\tprint(absent.map(ANONYMOUS FUNCTION (IMMUTABLE "
        "VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"absent\")\n"
        "\t\tDEFER r.close()\n"
        "\t\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"absent two\")\n"
        "\t\tDEFER s.close()\n"
        "\t\tRETURN x + 1\n"
        "\tEND).value_or(0))\n"
        "END FUNCTION main\n",
        "close box two 1\nclose box 1\n11\n"
        "close box two 11\nclose box 11\n21\n21\n"
        "close map two 41\nclose map 41\n42\n0\n");
    expect_matches_vm(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        NAMED_RES
        "PRIVATE FUNCTION work() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"work\")\n"
        "\tDEFER r.close()\n"
        "\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"work two\")\n"
        "\tDEFER s.close()\n"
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
        "close work two\nclose work\n"
        "generator cleanup\n7\n"
        "close work two\nclose work\n"
        "async cleanup\n7\n");

    /* Recursion through a two-cleanup body unwinds in
       frame order, and unbounded recursion stops at the
       shared depth limit with the VM diagnostic while
       every registered cleanup pair runs suppressed. */
    expect_matches_vm(
        NAMED_RES
        "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(name: "
        "\"cleanup {n}\")\n"
        "\tDEFER r.close()\n"
        "\tMUTABLE VALUE VARIABLE s: Res = NEW Res(name: "
        "\"cleanup two {n}\")\n"
        "\tDEFER s.close()\n"
        "\tIF n LESS THAN 3:\n"
        "\t\tRETURN dive(n + 1)\n"
        "\tEND\n"
        "\tRETURN n\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(dive(0))\n"
        "END FUNCTION main\n",
        "close cleanup two 3\nclose cleanup 3\n"
        "close cleanup two 2\nclose cleanup 2\n"
        "close cleanup two 1\nclose cleanup 1\n"
        "close cleanup two 0\nclose cleanup 0\n3\n");
    expect_error_matches_vm(
        RES_CLOSE
        "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: n)\n"
        "\tDEFER r.close()\n"
        "\tDEFER r.close()\n"
        "\tRETURN dive(n + 1)\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(dive(0))\n"
        "END FUNCTION main\n",
        "", "recursion limit");

    /* On-stack replacement: a cleanup registered before
       the loop rebases into the transferred frame and
       runs after it, while the loop cleanup pair splices
       each trip inside native code. */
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
