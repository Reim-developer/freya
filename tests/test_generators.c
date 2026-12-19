#include "runtime/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *COUNT_UP =
    "generator function count_up(limit: int) -> Iterator<int>:\n"
    "\tvar i: int = 0\n"
    "\twhile i < limit:\n"
    "\t\tyield i\n"
    "\t\ti += 1\n"
    "\tend\n"
    "end\n";

static void test_basic_and_exhaustion(void) {
    char source[4096];
    snprintf(source, sizeof source,
             "%s"
             "function main() -> void:\n"
             "\tfor x: int in count_up(3):\n"
             "\t\tprint(x)\n"
             "\tend\n"
             "\tlet g: Iterator<int> = count_up(2)\n"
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
        "generator function traced() -> Iterator<int>:\n"
        "\tprint(\"start\")\n"
        "\tyield 1\n"
        "\tprint(\"middle\")\n"
        "\tyield 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tlet g: Iterator<int> = traced()\n"
        "\tprint(\"created\")\n"
        "\tprint(g.take(1).sum())\n"
        "\tprint(g.sum())\n"
        "end\n",
        "created\nstart\n1\nmiddle\n2\n");
}

static void test_infinite_take_and_alias(void) {
    expect_no_leak(
        "generator function naturals() -> Iterator<int>:\n"
        "\tvar i: int = 0\n"
        "\twhile true:\n"
        "\t\tyield i\n"
        "\t\ti += 1\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(naturals().take(4).sum())\n"
        "\tlet g: Iterator<int> = naturals()\n"
        "\tlet h: Iterator<int> = g\n"
        "\tfor x: int in g:\n"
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
        "generator function inner(n: int) -> Iterator<int>:\n"
        "\tfor i: int in 0..n:\n"
        "\t\tyield i * 10\n"
        "\tend\n"
        "end\n"
        "function double(x: int) -> int:\n"
        "\treturn x * 2\n"
        "end\n"
        "generator function outer() -> Iterator<int>:\n"
        "\tlet add: fn(int) -> int = fn(x: int) -> int => x + 1\n"
        "\tfor v: int in inner(3).map(add):\n"
        "\t\tyield double(v)\n"
        "\tend\n"
        "\tyield inner(2).sum()\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(outer().sum())\n"
        "\tprint(outer().enumerate()"
        ".map(fn(p: Pair<int, int>) -> int => p.first + p.second)"
        ".sum())\n"
        "end\n",
        "76\n82\n");
}

static void test_generic_defaults_variadic_value(void) {
    expect_no_leak(
        "generator function repeat<T>(value: T, n: int) "
        "-> Iterator<T>:\n"
        "\tvar i: int = 0\n"
        "\twhile i < n:\n"
        "\t\tyield value\n"
        "\t\ti += 1\n"
        "\tend\n"
        "end\n"
        "generator function seeded(start: int = 5, rest: int...) "
        "-> Iterator<int>:\n"
        "\tyield start\n"
        "\tfor v: int in rest:\n"
        "\t\tyield v\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(repeat<string>(\"ab\", 3).collect().join(\"-\"))\n"
        "\tprint(seeded().sum())\n"
        "\tprint(seeded(1, 2, 3).sum())\n"
        "\tprint(seeded(start: 10).sum())\n"
        "\tlet f: fn(int, int[]) -> Iterator<int> = seeded\n"
        "\tprint(f(7, [8]).sum())\n"
        "end\n",
        "ab-ab-ab\n5\n6\n10\n15\n");
}

static void test_generator_lambda_captures(void) {
    expect_no_leak(
        "function main() -> void:\n"
        "\tvar base: int = 100\n"
        "\tlet g: fn(int) -> Iterator<int> = generator fn(n: int) "
        "-> Iterator<int>:\n"
        "\t\tfor i: int in 0..n:\n"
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
        "generator function words() -> Iterator<string>:\n"
        "\tlet held: string[] = [\"a\" + \"b\", \"c\" + \"d\"]\n"
        "\tvar i: int = 0\n"
        "\twhile true:\n"
        "\t\tyield held[0] + held[1]\n"
        "\t\ti += 1\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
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
        "function main() -> void:\n"
        "\tvar holder: Iterator<int> = "
        "[0].map(fn(x: int) -> int => x)\n"
        "\tlet make: fn() -> Iterator<int> = generator fn() "
        "-> Iterator<int>:\n"
        "\t\tlet cycle: Iterator<int>[] = [holder]\n"
        "\t\tyield len(cycle)\n"
        "\t\tyield 99\n"
        "\tend\n"
        "\tholder = make()\n"
        "\tprint(holder.take(1).sum())\n"
        "\tholder = [0].map(fn(x: int) -> int => x)\n"
        "\tvar i: int = 0\n"
        "\twhile i < 20000:\n"
        "\t\tlet s: string = \"churn\" + \"x\"\n"
        "\t\ti += len(s)\n"
        "\tend\n"
        "\tprint(i)\n"
        "end\n",
        "1\n20004\n");
}

static void test_error_inside_propagates(void) {
    RunResult result = run_source(
        "generator function bad() -> Iterator<int>:\n"
        "\tyield 1\n"
        "\tlet xs: int[] = [1]\n"
        "\tprint(xs[5])\n"
        "\tyield 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tfor x: int in bad():\n"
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
        "function main() -> void:\n"
        "\tvar holder: Iterator<int> = "
        "[0].map(fn(x: int) -> int => x)\n"
        "\tlet selfish: fn() -> Iterator<int> = generator fn() "
        "-> Iterator<int>:\n"
        "\t\tyield 1\n"
        "\t\tprint(holder.sum())\n"
        "\t\tyield 2\n"
        "\tend\n"
        "\tholder = selfish()\n"
        "\tfor x: int in holder:\n"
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
        "generator function g() -> Iterator<int>:\n"
        "\tlet held: string = \"held\" + \"!\"\n"
        "\tyield len(held)\n"
        "\tstd.exit(3)\n"
        "\tyield 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(g().sum())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(3, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
}

static void test_hostile_declarations(void) {
    expect_error("function main() -> void:\n"
                 "\tyield 1\n"
                 "end\n",
                 "yield outside a generator");
    expect_error("generator function g() -> Iterator<int>:\n"
                 "\tlet f: fn() -> int = fn() -> int:\n"
                 "\t\tyield 1\n"
                 "\t\treturn 2\n"
                 "\tend\n"
                 "\tyield f()\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "yield outside a generator");
    expect_error("generator function g() -> Iterator<int>:\n"
                 "\tyield \"no\"\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "yield type mismatch: expected int, found string");
    expect_error("generator function g() -> Iterator<int>:\n"
                 "\treturn 3\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "a generator cannot return a value");
    expect_error("generator function g() -> int:\n"
                 "\tyield 1\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "must return Iterator<T>");
    expect_error("generator function main() -> Iterator<int>:\n"
                 "\tyield 1\n"
                 "end\n",
                 "main cannot be a generator");
    expect_error("function main() -> void:\n"
                 "\tlet g: fn() -> Iterator<int> = generator fn() "
                 "-> Iterator<int> => [1].map(fn(x: int) -> int => x)\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "generator lambda must use a block body");
    /* ? has no Option/Result return to propagate through. */
    expect_error("generator function g() -> Iterator<int>:\n"
                 "\tlet maybe: Option<int> = Some(1)\n"
                 "\tyield maybe?\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "requires the enclosing function to return");
    /* Yield is a statement, not an expression. */
    expect_error("generator function g() -> Iterator<int>:\n"
                 "\tlet x: int = yield 1\n"
                 "\tyield x\n"
                 "end\n"
                 "function main() -> void:\n"
                 "\tprint(g().sum())\n"
                 "end\n",
                 "expected");
}

static void test_bare_return_and_match_yield(void) {
    expect_output(
        "generator function g() -> Iterator<int>:\n"
        "\tmatch 2:\n"
        "\t\t2:\n"
        "\t\t\tyield 20\n"
        "\t\tend\n"
        "\t\t_:\n"
        "\t\t\tyield 0\n"
        "\t\tend\n"
        "\tend\n"
        "\tyield 1\n"
        "\treturn\n"
        "\tyield 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(g().sum())\n"
        "end\n",
        "21\n");
}

static void test_jit_differential(void) {
    /* Generators and YIELD never compile natively; a hot scalar
       callee still does, with identical observable behavior. */
    const char *source =
        "function hot(n: int) -> int:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..n:\n"
        "\t\ttotal += i\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "generator function mixed() -> Iterator<int>:\n"
        "\tyield hot(10)\n"
        "\tyield hot(100)\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar i: int = 0\n"
        "\twhile i < 300:\n"
        "\t\thot(10)\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\tprint(mixed().sum())\n"
        "end\n";
    RunResult jitted = run_source_options(source, 1, 100);
    RunResult plain = run_source_options(source, 0, 100);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jitted.status,
                                  jitted.diagnostics);
    TEST_ASSERT_EQUAL_INT(0, plain.status);
    TEST_ASSERT_EQUAL_STRING("4995\n", jitted.output);
    TEST_ASSERT_EQUAL_STRING(plain.output, jitted.output);
#if defined(__x86_64__) && defined(__linux__)
    TEST_ASSERT_TRUE(jitted.stats.jit_compiled >= 1);
#else
    /* The JIT is x86-64 Linux only; elsewhere the differential
       still holds and nothing compiles natively. */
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
    RUN_TEST(test_jit_differential);
    return UNITY_END();
}
