#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    expect_output(source, expected);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static void test_lambda_and_function_values(void) {
    expect_output(
        "private function double(n: integer) returns integer:\n"
        "\treturn n * 2\n"
        "end\n"
        "private function apply(f: Function(integer) returns integer, value: integer) returns integer:\n"
        "\treturn f(value)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable add: Function(integer) returns integer = anonymous function (x: integer) returns integer => x + 1\n"
        "\tprint(add(41))\n"
        "\tprint(apply(double, 21))\n"
        "\tprint(apply(add, 1))\n"
        "end\n",
        "42\n42\n2\n");
}

static void test_capture_semantics(void) {
    /* Immutable captures copy at creation; mutable variable captures share one
       cell across the enclosing scope and every closure. */
    expect_output(
        "private function main() returns void:\n"
        "\tvariable base: integer = 10\n"
        "\tvariable read_base: Function() returns integer = anonymous function [capture base] () returns integer => base\n"
        "\tmutable variable count: integer = 0\n"
        "\tvariable inc: Function() returns integer = anonymous function [capture count] () returns integer:\n"
        "\t\tcount += 1\n"
        "\t\treturn count\n"
        "\tend\n"
        "\tvariable read_count: Function() returns integer = anonymous function [capture count] () returns integer => count\n"
        "\tcount = 40\n"
        "\tprint(read_base())\n"
        "\tprint(inc())\n"
        "\tprint(read_count())\n"
        "\tprint(count)\n"
        "end\n",
        "10\n41\n41\n41\n");
    /* Nested lambda captures propagate through the outer lambda. */
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 1\n"
        "\tvariable outer: Function() returns Function() returns integer = anonymous function "
        "[capture total] () returns Function() returns integer =>\n"
        "\t\tanonymous function [capture total] () returns integer:\n"
        "\t\t\ttotal += 10\n"
        "\t\t\treturn total\n"
        "\t\tend\n"
        "\tvariable inner: Function() returns integer = outer()\n"
        "\tprint(inner())\n"
        "\tprint(total)\n"
        "end\n",
        "11\n11\n");
}

static void test_escaping_and_storage(void) {
    expect_no_leak(
        "private structure Holder:\n"
        "\tpublic field callback: Function(integer) returns integer\n"
        "end\n"
        "private enumeration MaybeFn:\n"
        "\tSomeFn(Function(integer) returns integer)\n"
        "\tNoFn\n"
        "end\n"
        "private function make_adder(amount: integer) returns Function(integer) returns integer:\n"
        "\treturn anonymous function [capture amount] (x: integer) returns integer => x + amount\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable adders: (Function(integer) returns integer)[] = [make_adder(1), make_adder(10)]\n"
        "\tvariable holder: Holder = new Holder(callback: adders[1])\n"
        "\tvariable maybe: MaybeFn = MaybeFn::SomeFn(adders[0])\n"
        "\tprint(adders[0](41))\n"
        "\tprint(holder.callback(32))\n"
        "\tprint(match maybe { case SomeFn(f) => f(0), case NoFn => -1 })\n"
        "end\n",
        "42\n42\n1\n");
}

static void test_recursive_closure_and_generic_hof(void) {
    expect_output(
        "import std::typing from std as typing\n" "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
        "\treturn value\n"
        "end\n"
        "private generic function apply(f: Function(T) returns T, value: T) where T: typing::AnyType returns T:\n"
        "\treturn f(value)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable fact: Function(integer) returns integer = anonymous function [capture fact] (n: integer) returns integer =>\n"
        "\t\tn <= 1 ? 1 : n * fact(n - 1)\n"
        "\tprint(fact(6))\n"
        "\tvariable id: Function(integer) returns integer = identity<integer>\n"
        "\tprint(apply<integer>(id, 42))\n"
        "\tprint(apply<string>(anonymous function (s: string) returns string => s + \"!\", \"hi\"))\n"
        "end\n",
        "720\n42\nhi!\n");
}

static void test_closure_cycle_collected(void) {
    /* Closure -> captured mutable variable cell -> array -> closure is a cycle;
       churn must return live objects to baseline. */
    expect_no_leak(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..2000:\n"
        "\t\tmutable variable box: (Function() returns integer)[] = []\n"
        "\t\tvariable f: Function() returns integer = anonymous function [capture box, i] () returns integer => len(box) + i\n"
        "\t\tbox.push(f)\n"
        "\t\ttotal += box[0]()\n"
        "\tend\n"
        "\tprint(total > 0)\n"
        "end\n",
        "true\n");
}

static void test_closure_type_errors(void) {
    expect_error("private function main() returns void:\n"
                 "\tvariable f: Function(integer) returns integer = anonymous function (x: integer) returns integer => x\n"
                 "\tprint(f(1, 2))\n"
                 "end\n",
                 "expects 1 argument");
    expect_error("private function main() returns void:\n"
                 "\tvariable f: Function(integer) returns integer = anonymous function (x: string) returns integer => 1\n"
                 "end\n",
                 "expected Function(integer) returns integer");
    expect_error("private function main() returns void:\n"
                 "\tvariable f: Function(integer) returns integer = anonymous function (x: integer) returns integer => x\n"
                 "\tprint(f(\"x\"))\n"
                 "end\n",
                 "argument type mismatch");
    expect_error("import std::typing from std as typing\n" "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tvariable f: Function(integer) returns integer = identity\n"
                 "end\n",
                 "explicit type argument");
}

static void test_jit_differential_with_closures(void) {
    const char *source =
        "private function hot(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\ttotal += i\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable add: Function(integer) returns integer = anonymous function (x: integer) returns integer => x + hot(10)\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..200:\n"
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
