#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: registering a deferred cleanup allocated a
   heap closure for the synthesized cleanup lambda and
   paid three shared helpers per cleanup per trip - the
   closure creation, the record push, and the record
   discard at the spliced run - even where the cleanup
   body already spliced at its DEFER_RUN site. The inline
   transform now proves the cleanup local (its lambda
   never escapes the defer record) and registers it with
   its captures inline in the record: generated code
   writes the record directly when capacity remains and
   no finalizer is queued, the push after the creation
   emits nothing, and the discard binds the inline
   captures into the cleanup locals. A queued finalizer
   or a full record array takes the shared registration
   helper, which drains and grows exactly as the closure
   creation and push helpers did. Every consumer that
   cannot bind the captures directly - the segment run
   of a factory batch, the frame error unwind, a
   suspended frame pack - materializes the closure from
   the record there, and a closure-form record (registered
   on the VM before on-stack replacement, or capturing
   past the inline bound) still runs through the guarded
   splice. The teeth are the JIT helper counts: the hot
   cleanup loops entered three helpers per cleanup per
   trip before and enter a bounded number after. Capture
   modes, aliasing, finalizer order, error suppression,
   exit status, recursion, generator and asynchronous
   callers, and on-stack replacement all stay exact
   against the VM. */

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

/* The hot loop registers its cleanups with no helper per
   trip: the only per-trip helper left is the resource
   construction each shape builds once per trip, where
   the closure creation, push, and discard helpers entered
   three times per cleanup per trip on top of it. */
static void expect_hot(const char *label, const char *source,
                       const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    char message[160];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    snprintf(message, sizeof message,
             "%s: hot loop entered %zu native frames and "
             "%zu helpers over 20000 trips",
             label, jit.stats.jit_calls,
             jit.stats.jit_helper_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 10,
                             message);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_helper_calls < 20100,
                             message);
#else
    (void)label;
    (void)message;
#endif
}

void test_regression_306_cleanup_alloc_elimination(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Two and four cleanups capturing the resource: the
       sum is the two-cleanup callee sum of regression
       304, and neither loop enters a registration or
       discard helper per trip. A scalar capture and a
       string capture register inline the same way, a
       conditional cleanup registers only on its branch,
       and four captures fit the record inline. */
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
        "scalar capture",
        "PRIVATE FUNCTION bump(IMMUTABLE VALUE v: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN v + 1\n"
        "END FUNCTION bump\n"
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER bump(x)\n"
        "\tDEFER bump(x)\n"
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
        "string capture",
        "PRIVATE FUNCTION keep(IMMUTABLE VALUE t: string) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION keep\n"
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tIMMUTABLE VALUE VARIABLE s: string = "
        "\"abcdefghij\"\n"
        "\tDEFER keep(s)\n"
        "\tDEFER keep(s)\n"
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
        "conditional cleanup",
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tIF x GREATER THAN 0:\n"
        "\t\tDEFER r.close()\n"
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
        "200029999\n7\n");
    expect_hot(
        "four captures",
        "PRIVATE FUNCTION add4(IMMUTABLE VALUE a: integer, "
        "IMMUTABLE VALUE b: integer, IMMUTABLE VALUE c: "
        "integer, IMMUTABLE VALUE d: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b + c + d\n"
        "END FUNCTION add4\n"
        RES_CLOSE
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER add4(x, x, x, x)\n"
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

    /* Five captures past the inline bound keep the
       closure registration and the guarded splice, exact
       against the VM. A mutable capture cell shared with
       a returned closure observes the cleanup increments
       through the factory segment run, which materializes
       the inline record's closure there. A reference
       capture writes through to the caller's place, and
       an array capture mutated in the cleanup copies on
       write exactly as the closure capture did, leaving
       the original array unchanged. */
    expect_matches_vm(
        "PRIVATE FUNCTION add5(IMMUTABLE VALUE a: integer, "
        "IMMUTABLE VALUE b: integer, IMMUTABLE VALUE c: "
        "integer, IMMUTABLE VALUE d: integer, IMMUTABLE "
        "VALUE e: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tRETURN a + b + c + d + e\n"
        "END FUNCTION add5\n"
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER add5(x, x, x, x, x)\n"
        "\tRETURN x + 1\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(work(1))\n"
        "\tprint(work(2))\n"
        "END FUNCTION main\n",
        "2\n3\n");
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
        "\tprint(make(40)())\n"
        "\tprint(make(1)())\n"
        "END FUNCTION main\n",
        "42\n3\n");
    expect_matches_vm(
        "PRIVATE FUNCTION bump(MUTABLE REFERENCE v: "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND v + 1 TO v\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION work(MUTABLE REFERENCE total: "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tDEFER bump(total)\n"
        "\tDEFER bump(total)\n"
        "\tBIND total + 10 TO total\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\twork(total)\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "12\n");
    expect_matches_vm(
        "PRIVATE FUNCTION grow(MUTABLE VALUE xs: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\txs.push(99)\n"
        "\tprint(len(xs))\n"
        "END FUNCTION grow\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2, 3 END\n"
        "\tDEFER grow(xs)\n"
        "\tprint(len(xs))\n"
        "END FUNCTION main\n",
        "3\n4\n");

    /* Generator locals declared between cleanups drop in
       destruction order against the inline records, and
       USING registers its close inline. A synchronous
       cleanup callee called from a generator and an
       asynchronous function registers and runs inline
       before it returns, while the generator and async
       cleanups keep their suspended-frame order. */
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
        "\tRETURN 7\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(work())\n"
        "\tUSING MUTABLE VALUE u: Res = NEW Res(name: "
        "\"using\"):\n"
        "\t\tMUTABLE VALUE VARIABLE v: Res = NEW Res(name: "
        "\"inner\")\n"
        "\t\tDEFER v.close()\n"
        "\t\tprint(\"using body\")\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "1\n1\ncleanup b\nclose two\ncleanup a\n"
        "close one\n7\n"
        "using body\nclose inner\nclose using\n");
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

    /* Error paths materialize the inline records on the
       frame unwind: a body error runs both cleanups
       suppressed under the original diagnostic, the
       newest cleanup failing still runs the older and
       outer cleanups, and exit in a cleanup or the body
       keeps the first status with every cleanup run. */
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
        "\tprint(\"body\")\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE t: Res = NEW Res(name: "
        "\"outer\")\n"
        "\tDEFER t.close()\n"
        "\twork()\n"
        "END FUNCTION main\n",
        "body\nclose inner\nclose outer\n",
        "division by zero");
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

    /* Recursion through inline-registered cleanups
       unwinds in frame order, unbounded recursion stops
       at the shared depth limit with every pair run
       suppressed, and on-stack replacement rebases the
       closure-form record registered before the loop
       while the loop pair registers and discards inline
       inside native code. */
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
        TEST_ASSERT_TRUE_MESSAGE(
            jit.stats.jit_helper_calls < 20100,
            "OSR defer loop entered cleanup helpers per "
            "trip");
#endif
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
