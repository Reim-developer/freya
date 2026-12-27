#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_identity_and_box(void) {
    expect_output("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
    	"\tPUBLIC FIELD value: T\n"
    	"END STRUCTURE Box\n"
    	"PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tRETURN value\n"
    	"END FUNCTION identity\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE b: Box OF integer = NEW Box OF integer(value: 42)\n"
    	"\tprint(identity OF integer(b.value))\n"
    	"\tprint(identity OF string(\"freya\"))\n"
    	"END FUNCTION main\n",
                  "42\nfreya\n");
}

static void test_multiple_type_parameters(void) {
    expect_output("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC STRUCTURE Duo WHERE A: typing::AnyType, B: typing::AnyType:\n"
    	"\tPUBLIC FIELD first: A\n"
    	"\tPUBLIC FIELD second: B\n"
    	"END STRUCTURE Duo\n"
    	"PRIVATE GENERIC FUNCTION swap(pair: Duo OF A AND B) WHERE A: typing::AnyType, B: typing::AnyType RETURNS Duo OF B AND A:\n"
    	"\tRETURN NEW Duo OF B AND A( first: pair.second, second: pair.first )\n"
    	"END FUNCTION swap\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE p: Duo OF integer AND string = NEW Duo OF integer AND string(first: 7, second: \"x\")\n"
    	"\tVARIABLE q: Duo OF string AND integer = swap OF integer AND string(p)\n"
    	"\tprint(q.first)\n"
    	"\tprint(q.second)\n"
    	"END FUNCTION main\n",
                  "x\n7\n");
}

static void test_nested_generics_and_arrays(void) {
    expect_output("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
    	"\tPUBLIC FIELD value: T\n"
    	"END STRUCTURE Box\n"
    	"PRIVATE GENERIC FUNCTION wrap(value: T) WHERE T: typing::AnyType RETURNS Box OF T:\n"
    	"\tRETURN NEW Box OF T(value: value)\n"
    	"END FUNCTION wrap\n"
    	"PRIVATE GENERIC FUNCTION first(items: ARRAY OF T) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tRETURN items AT 0\n"
    	"END FUNCTION first\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE b: Box OF (Box OF integer) = wrap OF (Box OF integer)(NEW Box OF integer(value: 42))\n"
    	"\tprint(b.value.value)\n"
    	"\tprint(first OF string(ARRAY \"a\", \"b\" END))\n"
    	"\tVARIABLE boxes: ARRAY OF (Box OF integer) = ARRAY NEW Box OF integer(value: 1), NEW Box OF integer(value: 2) END\n"
    	"\tprint(boxes AT 1.value)\n"
    	"END FUNCTION main\n",
                  "42\na\n2\n");
}

static void test_generic_recursion_same_instantiation(void) {
    expect_output("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION count(value: T, n: integer) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tIF n LESS THAN OR EQUAL 0:\n"
    	"\t\tRETURN value\n"
    	"\tEND\n"
    	"\tRETURN count OF T(value, n - 1)\n"
    	"END FUNCTION count\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(count OF integer(42, 100))\n"
    	"END FUNCTION main\n",
                  "42\n");
}

static void test_explicit_type_arguments_required(void) {
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tRETURN value\n"
    	"END FUNCTION identity\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(identity(42))\n"
    	"END FUNCTION main\n",
                 "requires 1 explicit type argument");
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
    	"\tPUBLIC FIELD value: T\n"
    	"END STRUCTURE Box\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tVARIABLE b: Box = NEW Box(value: 1)\n"
    	"\tprint(b.value)\n"
    	"END FUNCTION main\n",
                 "requires 1 explicit type argument");
}

static void test_wrong_type_argument_count(void) {
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tRETURN value\n"
    	"END FUNCTION identity\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(identity OF integer AND string(42))\n"
    	"END FUNCTION main\n",
                 "requires 1 explicit type argument(s), found 2");
}

static void test_unknown_type_argument(void) {
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tRETURN value\n"
    	"END FUNCTION identity\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(identity OF Nope(42))\n"
    	"END FUNCTION main\n",
                 "unknown type 'Nope'");
}

static void test_operations_on_bare_type_parameter(void) {
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION add(a: T, b: T) WHERE T: typing::AnyType RETURNS T:\n"
    	"\tRETURN a + b\n"
    	"END FUNCTION add\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(add OF integer(1, 2))\n"
    	"END FUNCTION main\n",
                 "found T and T");
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION same(a: T, b: T) WHERE T: typing::AnyType RETURNS boolean:\n"
    	"\tRETURN a EQUAL b\n"
    	"END FUNCTION same\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(same OF integer(1, 1))\n"
    	"END FUNCTION main\n",
                 "equality requires");
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION get(value: T) WHERE T: typing::AnyType RETURNS integer:\n"
    	"\tRETURN value.x\n"
    	"END FUNCTION get\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(get OF integer(1))\n"
    	"END FUNCTION main\n",
                 "field access requires a structure, found T");
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION show(value: T) WHERE T: typing::AnyType RETURNS void:\n"
    	"\tprint(value)\n"
    	"END FUNCTION show\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tshow OF integer(1)\n"
    	"END FUNCTION main\n",
                 "print cannot print a value of type T");
}

static void test_duplicate_and_shadowing_type_parameter(void) {
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC FUNCTION f(value: T) WHERE T: typing::AnyType, T: typing::AnyType RETURNS T:\n"
    	"\tRETURN value\n"
    	"END FUNCTION f\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f OF integer AND integer(1))\n"
    	"END FUNCTION main\n",
                 "declared twice");
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE STRUCTURE Box:\n"
    	"\tPUBLIC FIELD value: integer\n"
    	"END STRUCTURE Box\n"
    	"PRIVATE GENERIC FUNCTION f(value: Box) WHERE Box: typing::AnyType RETURNS Box:\n"
    	"\tRETURN value\n"
    	"END FUNCTION f\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f OF integer(1))\n"
    	"END FUNCTION main\n",
                 "shadows a structure type");
}

static void test_non_generic_with_type_arguments(void) {
    expect_error("PRIVATE FUNCTION f(value: integer) RETURNS integer:\n"
    	"\tRETURN value\n"
    	"END FUNCTION f\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f OF integer(1))\n"
    	"END FUNCTION main\n",
                 "is not generic");
}

static void test_instantiation_explosion_is_bounded(void) {
    expect_error("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
    	"\tPUBLIC FIELD value: T\n"
    	"END STRUCTURE Box\n"
    	"PRIVATE GENERIC FUNCTION f(value: T) WHERE T: typing::AnyType RETURNS integer:\n"
    	"\tVARIABLE b: Box OF T = NEW Box OF T(value: value)\n"
    	"\tRETURN f OF (Box OF T)(b)\n"
    	"END FUNCTION f\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(f OF integer(1))\n"
    	"END FUNCTION main\n",
                 "nested too deeply");
}

static void test_generic_container_cycle(void) {
    expect_output("IMPORT std::typing FROM std AS typing\n"
    	"PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
    	"\tPUBLIC FIELD value: T\n"
    	"END STRUCTURE Box\n"
    	"PRIVATE STRUCTURE Node:\n"
    	"\tPUBLIC FIELD items: ARRAY OF (Box OF Node)\n"
    	"\tPUBLIC FIELD value: integer\n"
    	"END STRUCTURE Node\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tMUTABLE VARIABLE total: integer = 0\n"
    	"\tFOR i: integer IN 0..100000:\n"
    	"\t\tMUTABLE VARIABLE nodes: ARRAY OF Node = ARRAY NEW Node(items: ARRAY END, value: i) END\n"
    	"\t\tBIND ARRAY NEW Box OF Node(value: nodes AT 0) END TO nodes AT 0.items\n"
    	"\t\tBIND total + nodes AT 0.items AT 0.value.value TO total\n"
    	"\tEND\n"
    	"\tprint(total)\n"
    	"END FUNCTION main\n",
                  "4999950000\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_identity_and_box);
    RUN_TEST(test_multiple_type_parameters);
    RUN_TEST(test_nested_generics_and_arrays);
    RUN_TEST(test_generic_recursion_same_instantiation);
    RUN_TEST(test_explicit_type_arguments_required);
    RUN_TEST(test_wrong_type_argument_count);
    RUN_TEST(test_unknown_type_argument);
    RUN_TEST(test_operations_on_bare_type_parameter);
    RUN_TEST(test_duplicate_and_shadowing_type_parameter);
    RUN_TEST(test_non_generic_with_type_arguments);
    RUN_TEST(test_instantiation_explosion_is_bounded);
    RUN_TEST(test_generic_container_cycle);
    return UNITY_END();
}
