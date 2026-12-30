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
        "PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n * 2\n"
        "END FUNCTION double\n"
        "PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer, IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN f(value)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + 1\n"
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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE base: integer = 10\n"
        "\tIMMUTABLE VALUE VARIABLE read_base: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE base () RETURNS IMMUTABLE VALUE integer THEN base\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE inc: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t\tRETURN count\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE read_count: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer THEN count\n"
        "\tBIND 40 TO count\n"
        "\tprint(read_base())\n"
        "\tprint(inc())\n"
        "\tprint(read_count())\n"
        "\tprint(count)\n"
        "END FUNCTION main\n",
        "10\n41\n41\n41\n");
    /* Nested lambda captures propagate through the outer lambda. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE total () RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer THEN\n"
        "\t\tANONYMOUS FUNCTION CAPTURE MUTABLE VALUE total () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND total + 10 TO total\n"
        "\t\t\tRETURN total\n"
        "\t\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Function() RETURNS IMMUTABLE VALUE integer = outer()\n"
        "\tprint(inner())\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "11\n11\n");
}

static void test_escaping_and_storage(void) {
    expect_no_leak(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD callback: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE ENUMERATION MaybeFn:\n"
        "\tSomeFn(Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer)\n"
        "\tNoFn\n"
        "END ENUMERATION MaybeFn\n"
        "PRIVATE FUNCTION make_adder(IMMUTABLE VALUE amount: integer) RETURNS IMMUTABLE VALUE Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE amount (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + amount\n"
        "END FUNCTION make_adder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE adders: ARRAY OF (Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer) = ARRAY make_adder(1), make_adder(10) END\n"
        "\tIMMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(callback: adders AT 1)\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: MaybeFn = MaybeFn::SomeFn(adders AT 0)\n"
        "\tprint(adders AT 0(41))\n"
        "\tprint(holder.callback(32))\n"
        "\tprint(MATCH maybe { CASE SomeFn(IMMUTABLE VALUE f) THEN f(0), CASE NoFn THEN -1 })\n"
        "END FUNCTION main\n",
        "42\n42\n1\n");
}

static void test_recursive_closure_and_generic_hof(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE GENERIC FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE T, IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN f(value)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE fact: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE fact (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN\n"
        "\t\tCHOOSE 1 WHEN n LESS THAN OR EQUAL 1 OTHERWISE n * fact(n - 1)\n"
        "\tprint(fact(6))\n"
        "\tIMMUTABLE VALUE VARIABLE id: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = identity OF integer\n"
        "\tprint(apply OF integer(id, 42))\n"
        "\tprint(apply OF string(ANONYMOUS FUNCTION (IMMUTABLE VALUE s: string) RETURNS IMMUTABLE VALUE string THEN s + \"!\", \"hi\"))\n"
        "END FUNCTION main\n",
        "720\n42\nhi!\n");
}

static void test_closure_cycle_collected(void) {
    /* Closure -> captured mutable variable cell -> array -> closure is a cycle;
       churn must return live objects to baseline. */
    expect_no_leak(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..2000:\n"
        "\t\tMUTABLE VALUE VARIABLE box: ARRAY OF (Function() RETURNS IMMUTABLE VALUE integer) = ARRAY END\n"
        "\t\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE box, IMMUTABLE VALUE i () RETURNS IMMUTABLE VALUE integer THEN len(box) + i\n"
        "\t\tbox.push(f)\n"
        "\t\tBIND total + box AT 0() TO total\n"
        "\tEND\n"
        "\tprint(total GREATER THAN 0)\n"
        "END FUNCTION main\n",
        "true\n");
}

static void test_closure_type_errors(void) {
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
    	"\tprint(f(1, 2))\n"
    	"END FUNCTION main\n",
                 "expects 1 argument");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: string) RETURNS IMMUTABLE VALUE integer THEN 1\n"
    	"END FUNCTION main\n",
                 "expected Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
    	"\tprint(f(\"x\"))\n"
    	"END FUNCTION main\n",
                 "argument type mismatch");
    expect_error("FROM std IMPORT typing\n"
    	"PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
    	"\tRETURN value\n"
    	"END FUNCTION identity\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = identity\n"
    	"END FUNCTION main\n",
                 "explicit type argument");
}

static void test_jit_differential_with_closures(void) {
    const char *source =
        "PRIVATE FUNCTION hot(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\tBIND total + i TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION hot\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + hot(10)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..200:\n"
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
