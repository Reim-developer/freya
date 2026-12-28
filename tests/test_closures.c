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
        "PRIVATE FUNCTION double(n: integer) RETURNS integer:\n"
        "\tRETURN n * 2\n"
        "END FUNCTION double\n"
        "PRIVATE FUNCTION apply(f: Function(integer) RETURNS integer, value: integer) RETURNS integer:\n"
        "\tRETURN f(value)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE add: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + 1\n"
        "\tprint(add(41))\n"
        "\tprint(apply(double, 21))\n"
        "\tprint(apply(add, 1))\n"
        "END FUNCTION main\n",
        "42\n42\n2\n");
}

static void test_capture_semantics(void) {
    /* Immutable captures copy at creation; mutable variable captures share one
       cell across the enclosing scope and every closure. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE base: integer = 10\n"
        "\tVARIABLE read_base: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE base () RETURNS integer THEN base\n"
        "\tMUTABLE VARIABLE count: integer = 0\n"
        "\tVARIABLE inc: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE count () RETURNS integer:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t\tRETURN count\n"
        "\tEND\n"
        "\tVARIABLE read_count: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE count () RETURNS integer THEN count\n"
        "\tBIND 40 TO count\n"
        "\tprint(read_base())\n"
        "\tprint(inc())\n"
        "\tprint(read_count())\n"
        "\tprint(count)\n"
        "END FUNCTION main\n",
        "10\n41\n41\n41\n");
    /* Nested lambda captures propagate through the outer lambda. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE total: integer = 1\n"
        "\tVARIABLE outer: Function() RETURNS Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE total () RETURNS Function() RETURNS integer THEN\n"
        "\t\tANONYMOUS FUNCTION CAPTURE total () RETURNS integer:\n"
        "\t\t\tBIND total + 10 TO total\n"
        "\t\t\tRETURN total\n"
        "\t\tEND\n"
        "\tVARIABLE inner: Function() RETURNS integer = outer()\n"
        "\tprint(inner())\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "11\n11\n");
}

static void test_escaping_and_storage(void) {
    expect_no_leak(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC FIELD callback: Function(integer) RETURNS integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE ENUMERATION MaybeFn:\n"
        "\tSomeFn(Function(integer) RETURNS integer)\n"
        "\tNoFn\n"
        "END ENUMERATION MaybeFn\n"
        "PRIVATE FUNCTION make_adder(amount: integer) RETURNS Function(integer) RETURNS integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE amount (x: integer) RETURNS integer THEN x + amount\n"
        "END FUNCTION make_adder\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE adders: ARRAY OF (Function(integer) RETURNS integer) = ARRAY make_adder(1), make_adder(10) END\n"
        "\tVARIABLE holder: Holder = NEW Holder(callback: adders AT 1)\n"
        "\tVARIABLE maybe: MaybeFn = MaybeFn::SomeFn(adders AT 0)\n"
        "\tprint(adders AT 0(41))\n"
        "\tprint(holder.callback(32))\n"
        "\tprint(MATCH maybe { CASE SomeFn(f) THEN f(0), CASE NoFn THEN -1 })\n"
        "END FUNCTION main\n",
        "42\n42\n1\n");
}

static void test_recursive_closure_and_generic_hof(void) {
    expect_output(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE GENERIC FUNCTION apply(f: Function(T) RETURNS T, value: T) WHERE T: typing::AnyType RETURNS T:\n"
        "\tRETURN f(value)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE fact: Function(integer) RETURNS integer = ANONYMOUS FUNCTION CAPTURE fact (n: integer) RETURNS integer THEN\n"
        "\t\tCHOOSE 1 WHEN n LESS THAN OR EQUAL 1 OTHERWISE n * fact(n - 1)\n"
        "\tprint(fact(6))\n"
        "\tVARIABLE id: Function(integer) RETURNS integer = identity OF integer\n"
        "\tprint(apply OF integer(id, 42))\n"
        "\tprint(apply OF string(ANONYMOUS FUNCTION (s: string) RETURNS string THEN s + \"!\", \"hi\"))\n"
        "END FUNCTION main\n",
        "720\n42\nhi!\n");
}

static void test_closure_cycle_collected(void) {
    /* Closure -> captured mutable variable cell -> array -> closure is a cycle;
       churn must return live objects to baseline. */
    expect_no_leak(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR i: integer IN 0..2000:\n"
        "\t\tMUTABLE VARIABLE box: ARRAY OF (Function() RETURNS integer) = ARRAY END\n"
        "\t\tVARIABLE f: Function() RETURNS integer = ANONYMOUS FUNCTION CAPTURE box, i () RETURNS integer THEN len(box) + i\n"
        "\t\tbox.push(f)\n"
        "\t\tBIND total + box AT 0() TO total\n"
        "\tEND\n"
        "\tprint(total GREATER THAN 0)\n"
        "END FUNCTION main\n",
        "true\n");
}

static void test_closure_type_errors(void) {
    expect_error("PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x\n"
    	"\tprint(f(1, 2))\n"
    	"END FUNCTION main\n",
                 "expects 1 argument");
    expect_error("PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: string) RETURNS integer THEN 1\n"
    	"END FUNCTION main\n",
                 "expected Function(integer) RETURNS integer");
    expect_error("PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE f: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x\n"
    	"\tprint(f(\"x\"))\n"
    	"END FUNCTION main\n",
                 "argument type mismatch");
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tRETURN value\n"
    	"END FUNCTION identity\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE f: Function(integer) RETURNS integer = identity\n"
    	"END FUNCTION main\n",
                 "explicit type argument");
}

static void test_jit_differential_with_closures(void) {
    const char *source =
        "PRIVATE FUNCTION hot(n: integer) RETURNS integer:\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR i: integer IN 0..n:\n"
        "\t\tBIND total + i TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION hot\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE add: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + hot(10)\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tFOR i: integer IN 0..200:\n"
        "\t\tBIND total + add(i) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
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
