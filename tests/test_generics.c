#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_identity_and_box(void) {
    expect_output("import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
                  "\tpublic field value: T\n"
                  "end\n"
                  "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
                  "\treturn value\n"
                  "end\n"
                  "private function main() returns void:\n"
                  "\tvariable b: Box<integer> = new Box<integer>(value: 42)\n"
                  "\tprint(identity<integer>(b.value))\n"
                  "\tprint(identity<string>(\"freya\"))\n"
                  "end\n",
                  "42\nfreya\n");
}

static void test_multiple_type_parameters(void) {
    expect_output("import std::typing from std as typing\n" "private generic structure Duo where A: typing::AnyType, B: typing::AnyType:\n"
                  "\tpublic field first: A\n"
                  "\tpublic field second: B\n"
                  "end\n"
                  "private generic function swap(pair: Duo<A, B>) where A: typing::AnyType, B: typing::AnyType returns Duo<B, A>:\n"
                  "\treturn new Duo<B, A>( first: pair.second, "
                  "second: pair.first )\n"
                  "end\n"
                  "private function main() returns void:\n"
                  "\tvariable p: Duo<integer, string> = "
                  "new Duo<integer, string>(first: 7, second: \"x\")\n"
                  "\tvariable q: Duo<string, integer> = swap<integer, string>(p)\n"
                  "\tprint(q.first)\n"
                  "\tprint(q.second)\n"
                  "end\n",
                  "x\n7\n");
}

static void test_nested_generics_and_arrays(void) {
    expect_output("import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
                  "\tpublic field value: T\n"
                  "end\n"
                  "private generic function wrap(value: T) where T: typing::AnyType returns Box<T>:\n"
                  "\treturn new Box<T>(value: value)\n"
                  "end\n"
                  "private generic function first(items: T[]) where T: typing::AnyType returns T:\n"
                  "\treturn items[0]\n"
                  "end\n"
                  "private function main() returns void:\n"
                  "\tvariable b: Box<Box<integer>> = "
                  "wrap<Box<integer>>(new Box<integer>(value: 42))\n"
                  "\tprint(b.value.value)\n"
                  "\tprint(first<string>([\"a\", \"b\"]))\n"
                  "\tvariable boxes: Box<integer>[] = [new Box<integer>(value: 1), "
                  "new Box<integer>(value: 2)]\n"
                  "\tprint(boxes[1].value)\n"
                  "end\n",
                  "42\na\n2\n");
}

static void test_generic_recursion_same_instantiation(void) {
    expect_output("import std::typing from std as typing\n" "private generic function count(value: T, n: integer) where T: typing::AnyType returns T:\n"
                  "\tif n <= 0:\n"
                  "\t\treturn value\n"
                  "\tend\n"
                  "\treturn count<T>(value, n - 1)\n"
                  "end\n"
                  "private function main() returns void:\n"
                  "\tprint(count<integer>(42, 100))\n"
                  "end\n",
                  "42\n");
}

static void test_explicit_type_arguments_required(void) {
    expect_error("import std::typing from std as typing\n" "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(identity(42))\n"
                 "end\n",
                 "requires 1 explicit type argument");
    expect_error("import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
                 "\tpublic field value: T\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tvariable b: Box = new Box(value: 1)\n"
                 "\tprint(b.value)\n"
                 "end\n",
                 "requires 1 explicit type argument");
}

static void test_wrong_type_argument_count(void) {
    expect_error("import std::typing from std as typing\n" "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(identity<integer, string>(42))\n"
                 "end\n",
                 "requires 1 explicit type argument(s), found 2");
}

static void test_unknown_type_argument(void) {
    expect_error("import std::typing from std as typing\n" "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(identity<Nope>(42))\n"
                 "end\n",
                 "unknown type 'Nope'");
}

static void test_operations_on_bare_type_parameter(void) {
    expect_error("import std::typing from std as typing\n" "private generic function add(a: T, b: T) where T: typing::AnyType returns T:\n"
                 "\treturn a + b\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(add<integer>(1, 2))\n"
                 "end\n",
                 "found T and T");
    expect_error("import std::typing from std as typing\n" "private generic function same(a: T, b: T) where T: typing::AnyType returns boolean:\n"
                 "\treturn a == b\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(same<integer>(1, 1))\n"
                 "end\n",
                 "equality requires");
    expect_error("import std::typing from std as typing\n" "private generic function get(value: T) where T: typing::AnyType returns integer:\n"
                 "\treturn value.x\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(get<integer>(1))\n"
                 "end\n",
                 "field access requires a structure, found T");
    expect_error("import std::typing from std as typing\n" "private generic function show(value: T) where T: typing::AnyType returns void:\n"
                 "\tprint(value)\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tshow<integer>(1)\n"
                 "end\n",
                 "print cannot print a value of type T");
}

static void test_duplicate_and_shadowing_type_parameter(void) {
    expect_error("import std::typing from std as typing\n" "private generic function f(value: T) where T: typing::AnyType, T: typing::AnyType returns T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(f<integer, integer>(1))\n"
                 "end\n",
                 "declared twice");
    expect_error("import std::typing from std as typing\n" "private structure Box:\n"
                 "\tpublic field value: integer\n"
                 "end\n"
                 "private generic function f(value: Box) where Box: typing::AnyType returns Box:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(f<integer>(1))\n"
                 "end\n",
                 "shadows a structure type");
}

static void test_non_generic_with_type_arguments(void) {
    expect_error("private function f(value: integer) returns integer:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(f<integer>(1))\n"
                 "end\n",
                 "is not generic");
}

static void test_instantiation_explosion_is_bounded(void) {
    expect_error("import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
                 "\tpublic field value: T\n"
                 "end\n"
                 "private generic function f(value: T) where T: typing::AnyType returns integer:\n"
                 "\tvariable b: Box<T> = new Box<T>(value: value)\n"
                 "\treturn f<Box<T>>(b)\n"
                 "end\n"
                 "private function main() returns void:\n"
                 "\tprint(f<integer>(1))\n"
                 "end\n",
                 "nested too deeply");
}

static void test_generic_container_cycle(void) {
    expect_output("import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
                  "\tpublic field value: T\n"
                  "end\n"
                  "private structure Node:\n"
                  "\tpublic field items: Box<Node>[]\n"
                  "\tpublic field value: integer\n"
                  "end\n"
                  "private function main() returns void:\n"
                  "\tmutable variable total: integer = 0\n"
                  "\tfor i: integer in 0..100000:\n"
                  "\t\tmutable variable nodes: Node[] = "
                  "[new Node(items: [], value: i)]\n"
                  "\t\tnodes[0].items = "
                  "[new Box<Node>(value: nodes[0])]\n"
                  "\t\ttotal = total + "
                  "nodes[0].items[0].value.value\n"
                  "\tend\n"
                  "\tprint(total)\n"
                  "end\n",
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
