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
    "private generator function count_up(limit: integer) returns Iterator<integer>:\n"
    "\tmutable variable i: integer = 0\n"
    "\twhile i < limit:\n"
    "\t\tyield i\n"
    "\t\ti += 1\n"
    "\tend\n"
    "end\n";

static void test_basic_and_exhaustion(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "private function main() returns void:\n"
             "\tfor x: integer in count_up(3):\n"
             "\t\tprint(x)\n"
             "\tend\n"
             "\tvariable g: Iterator<integer> = count_up(2)\n"
             "\tprint(g.sum())\n"
             /* Use after exhaustion stays exhausted. */
             "\tprint(g.count())\n"
             "\tprint(g.count())\n"
             "end\n",
             COUNT_UP);
    expect_no_leak(source, "0\n1\n2\n1\n0\n0\n");
}

static void test_body_is_lazy(void) {
    /* Creating a generator runs no body code; each pull resumes. */
    expect_output(
        "private generator function traced() returns Iterator<integer>:\n"
        "\tprint(\"start\")\n"
        "\tyield 1\n"
        "\tprint(\"middle\")\n"
        "\tyield 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable g: Iterator<integer> = traced()\n"
        "\tprint(\"created\")\n"
        "\tprint(g.take(1).sum())\n"
        "\tprint(g.sum())\n"
        "end\n",
        "created\nstart\n1\nmiddle\n2\n");
}

static void test_infinite_take_and_alias(void) {
    expect_no_leak(
        "private generator function naturals() returns Iterator<integer>:\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile true:\n"
        "\t\tyield i\n"
        "\t\ti += 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(naturals().take(4).sum())\n"
        "\tvariable g: Iterator<integer> = naturals()\n"
        "\tvariable h: Iterator<integer> = g\n"
        "\tfor x: integer in g:\n"
        "\t\tif x >= 2:\n"
        "\t\t\tbreak\n"
        "\t\tend\n"
        "\tend\n"
        /* Aliasing shares the cursor, as with adapters. */
        "\tprint(h.take(2).sum())\n"
        "end\n",
        "6\n7\n");
}

static void test_nested_calls_closures_adapters(void) {
    expect_no_leak(
        "private generator function inner(n: integer) returns Iterator<integer>:\n"
        "\tfor i: integer in 0..n:\n"
        "\t\tyield i * 10\n"
        "\tend\n"
        "end\n"
        "private function double(x: integer) returns integer:\n"
        "\treturn x * 2\n"
        "end\n"
        "private generator function outer() returns Iterator<integer>:\n"
        "\tvariable add: Function(integer) returns integer = anonymous function (x: integer) returns integer => x + 1\n"
        "\tfor v: integer in inner(3).map(add):\n"
        "\t\tyield double(v)\n"
        "\tend\n"
        "\tyield inner(2).sum()\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(outer().sum())\n"
        "\tprint(outer().enumerate()"
        ".map(anonymous function (p: Pair<integer, integer>) returns integer => p.first + p.second)"
        ".sum())\n"
        "end\n",
        "76\n82\n");
}

static void test_generic_defaults_variadic_value(void) {
    expect_no_leak(
        "import std::typing from std as typing\n" "private generic generator function repeat(value: T, n: integer) where T: typing::AnyType "
        "returns Iterator<T>:\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < n:\n"
        "\t\tyield value\n"
        "\t\ti += 1\n"
        "\tend\n"
        "end\n"
        "private generator function seeded(start: integer = 5, rest: integer...) "
        "returns Iterator<integer>:\n"
        "\tyield start\n"
        "\tfor v: integer in rest:\n"
        "\t\tyield v\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(repeat<string>(\"ab\", 3).collect().join(\"-\"))\n"
        "\tprint(seeded().sum())\n"
        "\tprint(seeded(1, 2, 3).sum())\n"
        "\tprint(seeded(start: 10).sum())\n"
        "\tvariable f: Function(integer, integer[]) returns Iterator<integer> = seeded\n"
        "\tprint(f(7, [8]).sum())\n"
        "end\n",
        "ab-ab-ab\n5\n6\n10\n15\n");
}

static void test_generator_lambda_captures(void) {
    expect_no_leak(
        "private function main() returns void:\n"
        "\tmutable variable base: integer = 100\n"
        "\tvariable g: Function(integer) returns Iterator<integer> = generator anonymous function [capture base] (n: integer) "
        "returns Iterator<integer>:\n"
        "\t\tfor i: integer in 0..n:\n"
        "\t\t\tbase += 1\n"
        "\t\t\tyield base + i\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(g(3).sum())\n"
        "\tprint(base)\n"
        "end\n",
        "309\n103\n");
}

static void test_drop_releases_suspended_locals(void) {
    /* Early break and take() drop the generator; suspended heap
       locals are released deterministically, not leaked. */
    expect_no_leak(
        "private generator function words() returns Iterator<string>:\n"
        "\tvariable held: string[] = [\"a\" + \"b\", \"c\" + \"d\"]\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile true:\n"
        "\t\tyield held[0] + held[1]\n"
        "\t\ti += 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tfor w: string in words():\n"
        "\t\tprint(w)\n"
        "\t\tbreak\n"
        "\tend\n"
        "\tprint(words().take(2).collect().join(\",\"))\n"
        "end\n",
        "abcd\nabcd,abcd\n");
}

static void test_cycle_through_generator_locals(void) {
    /* The suspended local array holds the generator itself; after
       the last external reference drops, the cycle is collected. */
    expect_no_leak(
        "private function main() returns void:\n"
        "\tmutable variable holder: Iterator<integer> = "
        "[0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tvariable make: Function() returns Iterator<integer> = generator anonymous function [capture holder] () "
        "returns Iterator<integer>:\n"
        "\t\tvariable cycle: Iterator<integer>[] = [holder]\n"
        "\t\tyield len(cycle)\n"
        "\t\tyield 99\n"
        "\tend\n"
        "\tholder = make()\n"
        "\tprint(holder.take(1).sum())\n"
        "\tholder = [0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 20000:\n"
        "\t\tvariable s: string = \"churn\" + \"x\"\n"
        "\t\ti += len(s)\n"
        "\tend\n"
        "\tprint(i)\n"
        "end\n",
        "1\n20004\n");
}

static void test_error_inside_propagates(void) {
    RunResult result = run_source(
        "private generator function bad() returns Iterator<integer>:\n"
        "\tyield 1\n"
        "\tvariable xs: integer[] = [1]\n"
        "\tprint(xs[5])\n"
        "\tyield 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tfor x: integer in bad():\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "end\n");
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
        "private function main() returns void:\n"
        "\tmutable variable holder: Iterator<integer> = "
        "[0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tvariable selfish: Function() returns Iterator<integer> = generator anonymous function [capture holder] () "
        "returns Iterator<integer>:\n"
        "\t\tyield 1\n"
        "\t\tprint(holder.sum())\n"
        "\t\tyield 2\n"
        "\tend\n"
        "\tholder = selfish()\n"
        "\tfor x: integer in holder:\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "already running"),
        result.diagnostics);
}

static void test_exit_inside_generator(void) {
    RunResult result = run_source(
        "private generator function g() returns Iterator<integer>:\n"
        "\tvariable held: string = \"held\" + \"!\"\n"
        "\tyield len(held)\n"
        "\texit(3)\n"
        "\tyield 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(g().sum())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(3, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
}

static void test_hostile_declarations(void) {
    expect_error("private function main() returns void:\n"
                 "\tyield 1\n"
                 "end\n",
                 "yield outside a generator");
    expect_error("private generator function g() returns Iterator<integer>:\n"
                 "\tvariable f: Function() returns integer = anonymous function () returns integer:\n"
                 "\t\tyield 1\n"
                 "\t\treturn 2\n"
                 "\tend\n"
                 "\tyield f()\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "yield outside a generator");
    expect_error("private generator function g() returns Iterator<integer>:\n"
                 "\tyield \"no\"\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "yield type mismatch: expected integer, found string");
    expect_error("private generator function g() returns Iterator<integer>:\n"
                 "\treturn 3\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "a generator cannot return a value");
    expect_error("private generator function g() returns integer:\n"
                 "\tyield 1\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "must return Iterator<T>");
    expect_error("private generator function main() returns Iterator<integer>:\n"
                 "\tyield 1\n"
                 "end\n",
                 "main cannot be a generator");
    expect_error("private function main() returns void:\n"
                 "\tvariable g: Function() returns Iterator<integer> = generator anonymous function () "
                 "returns Iterator<integer> => [1].map(anonymous function (x: integer) returns integer => x)\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "generator anonymous function must use a block body");
    /* otherwise has no Option/Result return to propagate through in a generator. */
    expect_error("private generator function g() returns Iterator<integer>:\n"
                 "\tvariable maybe: Option<integer> = Some(1)\n"
                 "\tyield maybe otherwise absent\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "requires the enclosing function to return");
    /* Yield is a statement, not an expression. */
    expect_error("private generator function g() returns Iterator<integer>:\n"
                 "\tvariable x: integer = yield 1\n"
                 "\tyield x\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "expected");
}

static void test_bare_return_and_match_yield(void) {
    expect_output(
        "private generator function g() returns Iterator<integer>:\n"
        "\tmatch 2:\n"
        "\t\tcase 2:\n"
        "\t\t\tyield 20\n"
        "\t\tend\n"
        "\t\tcase _:\n"
        "\t\t\tyield 0\n"
        "\t\tend\n"
        "\tend\n"
        "\tyield 1\n"
        "\treturn\n"
        "\tyield 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(g().sum())\n"
        "end\n",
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
        "private generator function inner(n: integer) returns Iterator<string>:\n"
        "\tvariable held: string[] = [\"a\" + \"b\", \"c\"]\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile true:\n"
        "\t\tyield held[0] + \"{i}\"\n"
        "\t\ti += 1\n"
        "\t\tif i >= n:\n"
        "\t\t\treturn\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private generator function outer() returns Iterator<integer>:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor s: string in inner(100):\n"
        "\t\ttotal += len(s)\n"
        "\t\tyield total\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(outer().take(4).sum())\n"
        "\tprint(inner(3).collect().join(\",\"))\n"
        "end\n");
    expect_jit_differential(
        "private function main() returns void:\n"
        "\tmutable variable base: integer = 10\n"
        "\tvariable g: Function(integer) returns Iterator<integer> = generator anonymous function [capture base] (n: integer) "
        "returns Iterator<integer>:\n"
        "\t\tfor i: integer in 0..n:\n"
        "\t\t\tbase += 1\n"
        "\t\t\tyield base * 100 + i\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(g(3).sum())\n"
        "\tprint(base)\n"
        "end\n");
}

static void test_jit_generator_errors_and_reentrancy(void) {
    /* A native arithmetic error after a yield, a helper error
       after a yield, and a reentrant pull of a running native
       generator all match the VM exactly. */
    expect_jit_differential(
        "private generator function bad() returns Iterator<integer>:\n"
        "\tyield 1\n"
        "\tmutable variable big: integer = 9223372036854775807\n"
        "\tyield big + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tfor x: integer in bad():\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "end\n");
    expect_jit_differential(
        "private generator function bad() returns Iterator<integer>:\n"
        "\tyield 1\n"
        "\tvariable xs: integer[] = [1]\n"
        "\tyield xs[9]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(bad().sum())\n"
        "end\n");
    expect_jit_differential(
        "private function main() returns void:\n"
        "\tmutable variable holder: Iterator<integer> = "
        "[0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tvariable selfish: Function() returns Iterator<integer> = generator anonymous function [capture holder] () "
        "returns Iterator<integer>:\n"
        "\t\tyield 1\n"
        "\t\tprint(holder.sum())\n"
        "\t\tyield 2\n"
        "\tend\n"
        "\tholder = selfish()\n"
        "\tfor x: integer in holder:\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "end\n");
}

static void test_jit_generator_gc_drop_and_cycle(void) {
    /* Aggressive collection while a native generator is
       suspended: its heap locals are owned roots, case and dropping
       it after take() releases them deterministically. */
    const char *words =
        "private generator function words() returns Iterator<string>:\n"
        "\tvariable held: string[] = [\"x\" + \"y\"]\n"
        "\twhile true:\n"
        "\t\tyield held[0]\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(words().take(3).collect().join(\",\"))\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 5000:\n"
        "\t\tvariable s: string = \"churn\" + \"x\"\n"
        "\t\ti += len(s)\n"
        "\tend\n"
        "\tprint(i)\n"
        "end\n";
    /* A cycle through a suspended native generator's locals is
       collected after the last external reference drops. */
    const char *cycle =
        "private function main() returns void:\n"
        "\tmutable variable holder: Iterator<integer> = "
        "[0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tvariable make: Function() returns Iterator<integer> = generator anonymous function [capture holder] () "
        "returns Iterator<integer>:\n"
        "\t\tvariable cycle: Iterator<integer>[] = [holder]\n"
        "\t\tyield len(cycle)\n"
        "\t\tyield 99\n"
        "\tend\n"
        "\tholder = make()\n"
        "\tprint(holder.take(1).sum())\n"
        "\tholder = [0].map(anonymous function (x: integer) returns integer => x)\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 20000:\n"
        "\t\tvariable s: string = \"churn\" + \"x\"\n"
        "\t\ti += len(s)\n"
        "\tend\n"
        "\tprint(i)\n"
        "end\n";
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
        "private generator function count_up(limit: integer) "
        "returns Iterator<integer>:\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < limit:\n"
        "\t\tyield i * i\n"
        "\t\ti += 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(count_up(20).sum())\n"
        "end\n";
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
        "private function hot(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\ttotal += i\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private generator function mixed() returns Iterator<integer>:\n"
        "\tyield hot(10)\n"
        "\tyield hot(100)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 300:\n"
        "\t\thot(10)\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\tprint(mixed().sum())\n"
        "end\n";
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
