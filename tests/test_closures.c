#include "freya/value.h"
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
    expect_output(source, expected);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static void test_lambda_and_function_values(void) {
    expect_output(
        "private function double(n: int) -> int:\n"
        "\treturn n * 2\n"
        "end\n"
        "private function apply(f: Function(int) -> int, value: int) -> int:\n"
        "\treturn f(value)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar add: Function(int) -> int = anonymous function (x: int) -> int => x + 1\n"
        "\tprint(add(41))\n"
        "\tprint(apply(double, 21))\n"
        "\tprint(apply(add, 1))\n"
        "end\n",
        "42\n42\n2\n");
}

static void test_capture_semantics(void) {
    /* Immutable captures copy at creation; mutable var captures share one
       cell across the enclosing scope and every closure. */
    expect_output(
        "private function main() -> void:\n"
        "\tvar base: int = 10\n"
        "\tvar read_base: Function() -> int = anonymous function [capture base] () -> int => base\n"
        "\tmutable var count: int = 0\n"
        "\tvar inc: Function() -> int = anonymous function [capture count] () -> int:\n"
        "\t\tcount += 1\n"
        "\t\treturn count\n"
        "\tend\n"
        "\tvar read_count: Function() -> int = anonymous function [capture count] () -> int => count\n"
        "\tcount = 40\n"
        "\tprint(read_base())\n"
        "\tprint(inc())\n"
        "\tprint(read_count())\n"
        "\tprint(count)\n"
        "end\n",
        "10\n41\n41\n41\n");
    /* Nested lambda captures propagate through the outer lambda. */
    expect_output(
        "private function main() -> void:\n"
        "\tmutable var total: int = 1\n"
        "\tvar outer: Function() -> Function() -> int = anonymous function "
        "[capture total] () -> Function() -> int =>\n"
        "\t\tanonymous function [capture total] () -> int:\n"
        "\t\t\ttotal += 10\n"
        "\t\t\treturn total\n"
        "\t\tend\n"
        "\tvar inner: Function() -> int = outer()\n"
        "\tprint(inner())\n"
        "\tprint(total)\n"
        "end\n",
        "11\n11\n");
}

static void test_escaping_and_storage(void) {
    expect_no_leak(
        "private struct Holder:\n"
        "\tpublic callback: Function(int) -> int\n"
        "end\n"
        "private enum MaybeFn:\n"
        "\tSomeFn(Function(int) -> int)\n"
        "\tNoFn\n"
        "end\n"
        "private function make_adder(amount: int) -> Function(int) -> int:\n"
        "\treturn anonymous function [capture amount] (x: int) -> int => x + amount\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar adders: (Function(int) -> int)[] = [make_adder(1), make_adder(10)]\n"
        "\tvar holder: Holder = Holder { callback: adders[1] }\n"
        "\tvar maybe: MaybeFn = MaybeFn::SomeFn(adders[0])\n"
        "\tprint(adders[0](41))\n"
        "\tprint(holder.callback(32))\n"
        "\tprint(match maybe { SomeFn(f) => f(0), NoFn => -1 })\n"
        "end\n",
        "42\n42\n1\n");
}

static void test_recursive_closure_and_generic_hof(void) {
    expect_output(
        "private function identity<T>(value: T) -> T:\n"
        "\treturn value\n"
        "end\n"
        "private function apply<T>(f: Function(T) -> T, value: T) -> T:\n"
        "\treturn f(value)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var fact: Function(int) -> int = anonymous function [capture fact] (n: int) -> int =>\n"
        "\t\tn <= 1 ? 1 : n * fact(n - 1)\n"
        "\tprint(fact(6))\n"
        "\tvar id: Function(int) -> int = identity<int>\n"
        "\tprint(apply<int>(id, 42))\n"
        "\tprint(apply<string>(anonymous function (s: string) -> string => s + \"!\", \"hi\"))\n"
        "end\n",
        "720\n42\nhi!\n");
}

static void test_closure_cycle_collected(void) {
    /* Closure -> captured mutable var cell -> array -> closure is a cycle;
       churn must return live objects to baseline. */
    expect_no_leak(
        "private function main() -> void:\n"
        "\tmutable var total: int = 0\n"
        "\tfor i: int in 0..2000:\n"
        "\t\tmutable var box: (Function() -> int)[] = []\n"
        "\t\tvar f: Function() -> int = anonymous function [capture box, i] () -> int => len(box) + i\n"
        "\t\tbox.push(f)\n"
        "\t\ttotal += box[0]()\n"
        "\tend\n"
        "\tprint(total > 0)\n"
        "end\n",
        "true\n");
}

static void test_closure_type_errors(void) {
    expect_error("private function main() -> void:\n"
                 "\tvar f: Function(int) -> int = anonymous function (x: int) -> int => x\n"
                 "\tprint(f(1, 2))\n"
                 "end\n",
                 "expects 1 argument");
    expect_error("private function main() -> void:\n"
                 "\tvar f: Function(int) -> int = anonymous function (x: string) -> int => 1\n"
                 "end\n",
                 "expected Function(int) -> int");
    expect_error("private function main() -> void:\n"
                 "\tvar f: Function(int) -> int = anonymous function (x: int) -> int => x\n"
                 "\tprint(f(\"x\"))\n"
                 "end\n",
                 "argument type mismatch");
    expect_error("private function identity<T>(value: T) -> T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tvar f: Function(int) -> int = identity\n"
                 "end\n",
                 "explicit type argument");
}

static void test_jit_differential_with_closures(void) {
    const char *source =
        "private function hot(n: int) -> int:\n"
        "\tmutable var total: int = 0\n"
        "\tfor i: int in 0..n:\n"
        "\t\ttotal += i\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar add: Function(int) -> int = anonymous function (x: int) -> int => x + hot(10)\n"
        "\tmutable var total: int = 0\n"
        "\tfor i: int in 0..200:\n"
        "\t\ttotal += add(i)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING("28900\n", jit.output);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_lambda_and_function_values);
    RUN_TEST(test_capture_semantics);
    RUN_TEST(test_escaping_and_storage);
    RUN_TEST(test_recursive_closure_and_generic_hof);
    RUN_TEST(test_closure_cycle_collected);
    RUN_TEST(test_closure_type_errors);
    RUN_TEST(test_jit_differential_with_closures);
    return UNITY_END();
}
