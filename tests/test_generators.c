#include "freya/gc.h"
#include "freya/jit.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *COUNT_UP =
    "PRIVATE GENERATOR FUNCTION count_up(limit: integer) RETURNS Iterator OF integer:\n"
    "\tMUTABLE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN limit:\n"
    "\t\tYIELD i\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "END FUNCTION count_up\n";

static void test_basic_and_exhaustion(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%sPRIVATE FUNCTION main() RETURNS void:\n"
             "\tFOR x: integer IN count_up(3):\n"
             "\t\tprint(x)\n"
             "\tEND\n"
             "\tVARIABLE g: Iterator OF integer = count_up(2)\n"
             "\tprint(g.sum())\n"
             /* Use after exhaustion stays exhausted. */
             "\tprint(g.count())\n"
             "\tprint(g.count())\n"
             "END FUNCTION main\n",
             COUNT_UP);
    expect_no_leak(source, "0\n1\n2\n1\n0\n0\n");
}

static void test_body_is_lazy(void) {
    /* Creating a generator runs no body code; each pull resumes. */
    expect_output(
        "PRIVATE GENERATOR FUNCTION traced() RETURNS Iterator OF integer:\n"
        "\tprint(\"start\")\n"
        "\tYIELD 1\n"
        "\tprint(\"middle\")\n"
        "\tYIELD 2\n"
        "END FUNCTION traced\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE g: Iterator OF integer = traced()\n"
        "\tprint(\"created\")\n"
        "\tprint(g.take(1).sum())\n"
        "\tprint(g.sum())\n"
        "END FUNCTION main\n",
        "created\nstart\n1\nmiddle\n2\n");
}

static void test_infinite_take_and_alias(void) {
    expect_no_leak(
        "PRIVATE GENERATOR FUNCTION naturals() RETURNS Iterator OF integer:\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE TRUE:\n"
        "\t\tYIELD i\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION naturals\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(naturals().take(4).sum())\n"
        "\tVARIABLE g: Iterator OF integer = naturals()\n"
        "\tVARIABLE h: Iterator OF integer = g\n"
        "\tFOR x: integer IN g:\n"
        "\t\tIF x GREATER THAN OR EQUAL 2:\n"
        "\t\t\tBREAK\n"
        "\t\tEND\n"
        "\tEND\n"
        /* Aliasing shares the cursor, as with adapters. */
        "\tprint(h.take(2).sum())\n"
        "END FUNCTION main\n",
        "6\n7\n");
}

static void test_nested_calls_closures_adapters(void) {
    expect_no_leak(
        "PRIVATE GENERATOR FUNCTION inner(n: integer) RETURNS Iterator OF integer:\n"
        "\tFOR i: integer IN 0..n:\n"
        "\t\tYIELD i * 10\n"
        "\tEND\n"
        "END FUNCTION inner\n"
        "PRIVATE FUNCTION double(x: integer) RETURNS integer:\n"
        "\tRETURN x * 2\n"
        "END FUNCTION double\n"
        "PRIVATE GENERATOR FUNCTION outer() RETURNS Iterator OF integer:\n"
        "\tVARIABLE add: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + 1\n"
        "\tFOR v: integer IN inner(3).map(add):\n"
        "\t\tYIELD double(v)\n"
        "\tEND\n"
        "\tYIELD inner(2).sum()\n"
        "END FUNCTION outer\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(outer().sum())\n"
        "\tprint(outer().enumerate().map(ANONYMOUS FUNCTION (p: Pair OF integer AND integer) RETURNS integer THEN p.first + p.second).sum())\n"
        "END FUNCTION main\n",
        "76\n82\n");
}

static void test_generic_defaults_variadic_value(void) {
    expect_no_leak(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC GENERATOR FUNCTION repeat(value: T, n: integer) WHERE T: typing::AnyType RETURNS Iterator OF T:\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN n:\n"
        "\t\tYIELD value\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION repeat\n"
        "PRIVATE GENERATOR FUNCTION seeded(start: integer = 5, rest: integer...) RETURNS Iterator OF integer:\n"
        "\tYIELD start\n"
        "\tFOR v: integer IN rest:\n"
        "\t\tYIELD v\n"
        "\tEND\n"
        "END FUNCTION seeded\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(repeat OF string(\"ab\", 3).collect().join(\"-\"))\n"
        "\tprint(seeded().sum())\n"
        "\tprint(seeded(1, 2, 3).sum())\n"
        "\tprint(seeded(start: 10).sum())\n"
        "\tVARIABLE f: Function(integer, ARRAY OF integer) RETURNS Iterator OF integer = seeded\n"
        "\tprint(f(7, ARRAY 8 END).sum())\n"
        "END FUNCTION main\n",
        "ab-ab-ab\n5\n6\n10\n15\n");
}

static void test_generator_lambda_captures(void) {
    expect_no_leak(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE base: integer = 100\n"
        "\tVARIABLE g: Function(integer) RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE base (n: integer) RETURNS Iterator OF integer:\n"
        "\t\tFOR i: integer IN 0..n:\n"
        "\t\t\tBIND base + 1 TO base\n"
        "\t\t\tYIELD base + i\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(g(3).sum())\n"
        "\tprint(base)\n"
        "END FUNCTION main\n",
        "309\n103\n");
}

static void test_drop_releases_suspended_locals(void) {
    /* Early break and take() drop the generator; suspended heap
       locals are released deterministically, not leaked. */
    expect_no_leak(
        "PRIVATE GENERATOR FUNCTION words() RETURNS Iterator OF string:\n"
        "\tVARIABLE held: ARRAY OF string = ARRAY \"a\" + \"b\", \"c\" + \"d\" END\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE TRUE:\n"
        "\t\tYIELD held AT 0 + held AT 1\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION words\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tFOR w: string IN words():\n"
        "\t\tprint(w)\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tprint(words().take(2).collect().join(\",\"))\n"
        "END FUNCTION main\n",
        "abcd\nabcd,abcd\n");
}

static void test_cycle_through_generator_locals(void) {
    /* The suspended local array holds the generator itself; after
       the last external reference drops, the cycle is collected. */
    expect_no_leak(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE holder: Iterator OF integer = ARRAY 0 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x)\n"
        "\tVARIABLE make: Function() RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE holder () RETURNS Iterator OF integer:\n"
        "\t\tVARIABLE cycle: ARRAY OF (Iterator OF integer) = ARRAY holder END\n"
        "\t\tYIELD len(cycle)\n"
        "\t\tYIELD 99\n"
        "\tEND\n"
        "\tBIND make() TO holder\n"
        "\tprint(holder.take(1).sum())\n"
        "\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x) TO holder\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tVARIABLE s: string = \"churn\" + \"x\"\n"
        "\t\tBIND i + len(s) TO i\n"
        "\tEND\n"
        "\tprint(i)\n"
        "END FUNCTION main\n",
        "1\n20004\n");
}

static void test_error_inside_propagates(void) {
    RunResult result = run_source(
        "PRIVATE GENERATOR FUNCTION bad() RETURNS Iterator OF integer:\n"
        "\tYIELD 1\n"
        "\tVARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tprint(xs AT 5)\n"
        "\tYIELD 2\n"
        "END FUNCTION bad\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tFOR x: integer IN bad():\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, ":4:"),
        result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "out of bounds"),
        result.diagnostics);
}

static void test_reentrant_pull_is_error(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE holder: Iterator OF integer = ARRAY 0 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x)\n"
        "\tVARIABLE selfish: Function() RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE holder () RETURNS Iterator OF integer:\n"
        "\t\tYIELD 1\n"
        "\t\tprint(holder.sum())\n"
        "\t\tYIELD 2\n"
        "\tEND\n"
        "\tBIND selfish() TO holder\n"
        "\tFOR x: integer IN holder:\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "already running"),
        result.diagnostics);
}

static void test_exit_inside_generator(void) {
    RunResult result = run_source(
        "PRIVATE GENERATOR FUNCTION g() RETURNS Iterator OF integer:\n"
        "\tVARIABLE held: string = \"held\" + \"!\"\n"
        "\tYIELD len(held)\n"
        "\texit(3)\n"
        "\tYIELD 2\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(g().sum())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(3, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
}

static void test_hostile_declarations(void) {
    expect_error("PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tYIELD 1\n"
    	"END FUNCTION main\n",
                 "yield outside a generator");
    expect_error("PRIVATE GENERATOR FUNCTION g() RETURNS Iterator OF integer:\n"
    	"\tVARIABLE f: Function() RETURNS integer = ANONYMOUS FUNCTION () RETURNS integer:\n"
    	"\t\tYIELD 1\n"
    	"\t\tRETURN 2\n"
    	"\tEND\n"
    	"\tYIELD f()\n"
    	"END FUNCTION g\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(g().sum())\n"
    	"END FUNCTION main\n",
                 "yield outside a generator");
    expect_error("PRIVATE GENERATOR FUNCTION g() RETURNS Iterator OF integer:\n"
    	"\tYIELD \"no\"\n"
    	"END FUNCTION g\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(g().sum())\n"
    	"END FUNCTION main\n",
                 "yield type mismatch: expected integer, found string");
    expect_error("PRIVATE GENERATOR FUNCTION g() RETURNS Iterator OF integer:\n"
    	"\tRETURN 3\n"
    	"END FUNCTION g\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(g().sum())\n"
    	"END FUNCTION main\n",
                 "a generator cannot return a value");
    expect_error("PRIVATE GENERATOR FUNCTION g() RETURNS integer:\n"
    	"\tYIELD 1\n"
    	"END FUNCTION g\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n",
                 "must return Iterator OF T");
    expect_error("PRIVATE GENERATOR FUNCTION main() RETURNS Iterator OF integer:\n"
    	"\tYIELD 1\n"
    	"END FUNCTION main\n",
                 "main cannot be a generator");
    expect_error("PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE g: Function() RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION () RETURNS Iterator OF integer THEN ARRAY 1 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x)\n"
    	"\tprint(g().sum())\n"
    	"END FUNCTION main\n",
                 "generator anonymous function must use a block body");
    /* otherwise has no Maybe/Result return to propagate through in a generator. */
    expect_error("PRIVATE GENERATOR FUNCTION g() RETURNS Iterator OF integer:\n"
    	"\tVARIABLE maybe: Maybe OF integer = Some(1)\n"
    	"\tYIELD maybe OTHERWISE ABSENT\n"
    	"END FUNCTION g\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(g().sum())\n"
    	"END FUNCTION main\n",
                 "requires the enclosing function to return");
    /* Yield is a statement, not an expression. */
    expect_error("PRIVATE GENERATOR FUNCTION g() RETURNS Iterator OF integer:\n"
    	"\tVARIABLE x: integer = YIELD 1\n"
    	"\tYIELD x\n"
    	"END FUNCTION g\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(g().sum())\n"
    	"END FUNCTION main\n",
                 "expected");
}

static void test_bare_return_and_match_yield(void) {
    expect_output(
        "PRIVATE GENERATOR FUNCTION g() RETURNS Iterator OF integer:\n"
        "\tMATCH 2:\n"
        "\t\tCASE 2:\n"
        "\t\t\tYIELD 20\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tYIELD 0\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tYIELD 1\n"
        "\tRETURN\n"
        "\tYIELD 2\n"
        "END FUNCTION g\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(g().sum())\n"
        "END FUNCTION main\n",
        "21\n");
}

/* Forced-JIT (threshold 1) versus no-JIT must agree on status,
   stdout, and diagnostics, and the generator body itself must
   compile on supported platforms. */
static void expect_jit_differential(const char *source) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "generator body did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#endif
}

static void test_jit_generator_state_machine(void) {
    /* Heap locals, operand temporaries, nested generators,
       closures, adapters, and an infinite generator with take,
       all resumed natively after every yield. */
    expect_jit_differential(
        "PRIVATE GENERATOR FUNCTION inner(n: integer) RETURNS Iterator OF string:\n"
        "\tVARIABLE held: ARRAY OF string = ARRAY \"a\" + \"b\", \"c\" END\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE TRUE:\n"
        "\t\tYIELD held AT 0 + \"{i}\"\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tIF i GREATER THAN OR EQUAL n:\n"
        "\t\t\tRETURN\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION inner\n"
        "PRIVATE GENERATOR FUNCTION outer() RETURNS Iterator OF integer:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR s: string IN inner(100):\n"
        "\t\tBIND total + len(s) TO total\n"
        "\t\tYIELD total\n"
        "\tEND\n"
        "END FUNCTION outer\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(outer().take(4).sum())\n"
        "\tprint(inner(3).collect().join(\",\"))\n"
        "END FUNCTION main\n");
    expect_jit_differential(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE base: integer = 10\n"
        "\tVARIABLE g: Function(integer) RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE base (n: integer) RETURNS Iterator OF integer:\n"
        "\t\tFOR i: integer IN 0..n:\n"
        "\t\t\tBIND base + 1 TO base\n"
        "\t\t\tYIELD base * 100 + i\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(g(3).sum())\n"
        "\tprint(base)\n"
        "END FUNCTION main\n");
}

static void test_jit_generator_errors_and_reentrancy(void) {
    /* A native arithmetic error after a yield, a helper error
       after a yield, and a reentrant pull of a running native
       generator all match the VM exactly. */
    expect_jit_differential(
        "PRIVATE GENERATOR FUNCTION bad() RETURNS Iterator OF integer:\n"
        "\tYIELD 1\n"
        "\tMUTABLE VARIABLE big: integer = 9223372036854775807\n"
        "\tYIELD big + 1\n"
        "END FUNCTION bad\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tFOR x: integer IN bad():\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    expect_jit_differential(
        "PRIVATE GENERATOR FUNCTION bad() RETURNS Iterator OF integer:\n"
        "\tYIELD 1\n"
        "\tVARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tYIELD xs AT 9\n"
        "END FUNCTION bad\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(bad().sum())\n"
        "END FUNCTION main\n");
    expect_jit_differential(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE holder: Iterator OF integer = ARRAY 0 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x)\n"
        "\tVARIABLE selfish: Function() RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE holder () RETURNS Iterator OF integer:\n"
        "\t\tYIELD 1\n"
        "\t\tprint(holder.sum())\n"
        "\t\tYIELD 2\n"
        "\tEND\n"
        "\tBIND selfish() TO holder\n"
        "\tFOR x: integer IN holder:\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "END FUNCTION main\n");
}

static void test_jit_generator_gc_drop_and_cycle(void) {
    /* Aggressive collection while a native generator is
       suspended: its heap locals are owned roots, case and dropping
       it after take() releases them deterministically. */
    const char *words =
        "PRIVATE GENERATOR FUNCTION words() RETURNS Iterator OF string:\n"
        "\tVARIABLE held: ARRAY OF string = ARRAY \"x\" + \"y\" END\n"
        "\tWHILE TRUE:\n"
        "\t\tYIELD held AT 0\n"
        "\tEND\n"
        "END FUNCTION words\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(words().take(3).collect().join(\",\"))\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 5000:\n"
        "\t\tVARIABLE s: string = \"churn\" + \"x\"\n"
        "\t\tBIND i + len(s) TO i\n"
        "\tEND\n"
        "\tprint(i)\n"
        "END FUNCTION main\n";
    /* A cycle through a suspended native generator's locals is
       collected after the last external reference drops. */
    const char *cycle =
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE holder: Iterator OF integer = ARRAY 0 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x)\n"
        "\tVARIABLE make: Function() RETURNS Iterator OF integer = GENERATOR ANONYMOUS FUNCTION CAPTURE holder () RETURNS Iterator OF integer:\n"
        "\t\tVARIABLE cycle: ARRAY OF (Iterator OF integer) = ARRAY holder END\n"
        "\t\tYIELD len(cycle)\n"
        "\t\tYIELD 99\n"
        "\tEND\n"
        "\tBIND make() TO holder\n"
        "\tprint(holder.take(1).sum())\n"
        "\tBIND ARRAY 0 END.map(ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x) TO holder\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tVARIABLE s: string = \"churn\" + \"x\"\n"
        "\t\tBIND i + len(s) TO i\n"
        "\tEND\n"
        "\tprint(i)\n"
        "END FUNCTION main\n";
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult jit = run_source_options(words, 1, 1);
    freya_gc_set_root_threshold(previous);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("xy,xy,xy\n5004\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 2);
#endif
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "heap objects leaked under JIT GC");
    baseline = freya_runtime_live_objects();
    jit = run_source_options(cycle, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1\n20004\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "cycle through native generator "
                                   "locals leaked");
    expect_jit_differential(words);
    expect_jit_differential(cycle);
}

static void test_jit_generator_compiles_mid_life(void) {
    /* Pulls count toward the threshold: the first pulls run on
       the VM, then the suspended state resumes natively. */
    const char *source =
        "PRIVATE GENERATOR FUNCTION count_up(limit: integer) RETURNS Iterator OF integer:\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN limit:\n"
        "\t\tYIELD i * i\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION count_up\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(count_up(20).sum())\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 5);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2470\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#endif
}

static void test_jit_differential(void) {
    /* The generator body and a hot scalar callee both compile
       natively, with identical observable behavior. */
    const char *source =
        "PRIVATE FUNCTION hot(n: integer) RETURNS integer:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR i: integer IN 0..n:\n"
        "\t\tBIND total + i TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION hot\n"
        "PRIVATE GENERATOR FUNCTION mixed() RETURNS Iterator OF integer:\n"
        "\tYIELD hot(10)\n"
        "\tYIELD hot(100)\n"
        "END FUNCTION mixed\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 300:\n"
        "\t\thot(10)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(mixed().sum())\n"
        "END FUNCTION main\n";
    RunResult jitted = run_source_options(source, 1, 1);
    RunResult plain = run_source_options(source, 0, 100);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jitted.status,
                                  jitted.diagnostics);
    TEST_ASSERT_EQUAL_INT(0, plain.status);
    TEST_ASSERT_EQUAL_STRING("4995\n", jitted.output);
    TEST_ASSERT_EQUAL_STRING(plain.output, jitted.output);
#if FREYA_JIT_SUPPORTED
    /* hot, mixed, and main all compile at threshold 1. */
    TEST_ASSERT_TRUE(jitted.stats.jit_compiled >= 2);
#else
    /* Unsupported platform: the differential still holds and
       nothing compiles natively. */
    TEST_ASSERT_EQUAL_UINT(0, jitted.stats.jit_compiled);
#endif
    TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_compiled);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_basic_and_exhaustion);
    RUN_TEST(test_body_is_lazy);
    RUN_TEST(test_infinite_take_and_alias);
    RUN_TEST(test_nested_calls_closures_adapters);
    RUN_TEST(test_generic_defaults_variadic_value);
    RUN_TEST(test_generator_lambda_captures);
    RUN_TEST(test_drop_releases_suspended_locals);
    RUN_TEST(test_cycle_through_generator_locals);
    RUN_TEST(test_error_inside_propagates);
    RUN_TEST(test_reentrant_pull_is_error);
    RUN_TEST(test_exit_inside_generator);
    RUN_TEST(test_hostile_declarations);
    RUN_TEST(test_bare_return_and_match_yield);
    RUN_TEST(test_jit_generator_state_machine);
    RUN_TEST(test_jit_generator_errors_and_reentrancy);
    RUN_TEST(test_jit_generator_gc_drop_and_cycle);
    RUN_TEST(test_jit_generator_compiles_mid_life);
    RUN_TEST(test_jit_differential);
    return UNITY_END();
}
