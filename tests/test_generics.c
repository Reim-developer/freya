#include "unity.h"
#include "test_util.h"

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

static void test_identity_and_box(void) {
    expect_output("private struct Box<T>:\n"
                  "\tpublic value: T\n"
                  "end\n"
                  "private function identity<T>(value: T) -> T:\n"
                  "\treturn value\n"
                  "end\n"
                  "private function main() -> void:\n"
                  "\tvar b: Box<int> = Box<int> { value: 42 }\n"
                  "\tprint(identity<int>(b.value))\n"
                  "\tprint(identity<string>(\"freya\"))\n"
                  "end\n",
                  "42\nfreya\n");
}

static void test_multiple_type_parameters(void) {
    expect_output("private struct Duo<A, B>:\n"
                  "\tpublic first: A\n"
                  "\tpublic second: B\n"
                  "end\n"
                  "private function swap<A, B>(pair: Duo<A, B>) -> Duo<B, A>:\n"
                  "\treturn Duo<B, A> { first: pair.second, "
                  "second: pair.first }\n"
                  "end\n"
                  "private function main() -> void:\n"
                  "\tvar p: Duo<int, string> = "
                  "Duo<int, string> { first: 7, second: \"x\" }\n"
                  "\tvar q: Duo<string, int> = swap<int, string>(p)\n"
                  "\tprint(q.first)\n"
                  "\tprint(q.second)\n"
                  "end\n",
                  "x\n7\n");
}

static void test_nested_generics_and_arrays(void) {
    expect_output("private struct Box<T>:\n"
                  "\tpublic value: T\n"
                  "end\n"
                  "private function wrap<T>(value: T) -> Box<T>:\n"
                  "\treturn Box<T> { value: value }\n"
                  "end\n"
                  "private function first<T>(items: T[]) -> T:\n"
                  "\treturn items[0]\n"
                  "end\n"
                  "private function main() -> void:\n"
                  "\tvar b: Box<Box<int>> = "
                  "wrap<Box<int>>(Box<int> { value: 42 })\n"
                  "\tprint(b.value.value)\n"
                  "\tprint(first<string>([\"a\", \"b\"]))\n"
                  "\tvar boxes: Box<int>[] = [Box<int> { value: 1 }, "
                  "Box<int> { value: 2 }]\n"
                  "\tprint(boxes[1].value)\n"
                  "end\n",
                  "42\na\n2\n");
}

static void test_generic_recursion_same_instantiation(void) {
    expect_output("private function count<T>(value: T, n: int) -> T:\n"
                  "\tif n <= 0:\n"
                  "\t\treturn value\n"
                  "\tend\n"
                  "\treturn count<T>(value, n - 1)\n"
                  "end\n"
                  "private function main() -> void:\n"
                  "\tprint(count<int>(42, 100))\n"
                  "end\n",
                  "42\n");
}

static void test_explicit_type_arguments_required(void) {
    expect_error("private function identity<T>(value: T) -> T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(identity(42))\n"
                 "end\n",
                 "requires 1 explicit type argument");
    expect_error("private struct Box<T>:\n"
                 "\tpublic value: T\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tvar b: Box = Box { value: 1 }\n"
                 "\tprint(b.value)\n"
                 "end\n",
                 "requires 1 explicit type argument");
}

static void test_wrong_type_argument_count(void) {
    expect_error("private function identity<T>(value: T) -> T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(identity<int, string>(42))\n"
                 "end\n",
                 "requires 1 explicit type argument(s), found 2");
}

static void test_unknown_type_argument(void) {
    expect_error("private function identity<T>(value: T) -> T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(identity<Nope>(42))\n"
                 "end\n",
                 "unknown type 'Nope'");
}

static void test_operations_on_bare_type_parameter(void) {
    expect_error("private function add<T>(a: T, b: T) -> T:\n"
                 "\treturn a + b\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(add<int>(1, 2))\n"
                 "end\n",
                 "found T and T");
    expect_error("private function same<T>(a: T, b: T) -> bool:\n"
                 "\treturn a == b\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(same<int>(1, 1))\n"
                 "end\n",
                 "equality requires");
    expect_error("private function get<T>(value: T) -> int:\n"
                 "\treturn value.x\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(get<int>(1))\n"
                 "end\n",
                 "field access requires a struct, found T");
    expect_error("private function show<T>(value: T) -> void:\n"
                 "\tprint(value)\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tshow<int>(1)\n"
                 "end\n",
                 "print cannot print a value of type T");
}

static void test_duplicate_and_shadowing_type_parameter(void) {
    expect_error("private function f<T, T>(value: T) -> T:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(f<int, int>(1))\n"
                 "end\n",
                 "declared twice");
    expect_error("private struct Box:\n"
                 "\tpublic value: int\n"
                 "end\n"
                 "private function f<Box>(value: Box) -> Box:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(f<int>(1))\n"
                 "end\n",
                 "shadows a struct type");
}

static void test_non_generic_with_type_arguments(void) {
    expect_error("private function f(value: int) -> int:\n"
                 "\treturn value\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(f<int>(1))\n"
                 "end\n",
                 "is not generic");
}

static void test_instantiation_explosion_is_bounded(void) {
    expect_error("private struct Box<T>:\n"
                 "\tpublic value: T\n"
                 "end\n"
                 "private function f<T>(value: T) -> int:\n"
                 "\tvar b: Box<T> = Box<T> { value: value }\n"
                 "\treturn f<Box<T>>(b)\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(f<int>(1))\n"
                 "end\n",
                 "nested too deeply");
}

static void test_generic_container_cycle(void) {
    expect_output("private struct Box<T>:\n"
                  "\tpublic value: T\n"
                  "end\n"
                  "private struct Node:\n"
                  "\tpublic items: Box<Node>[]\n"
                  "\tpublic value: int\n"
                  "end\n"
                  "private function main() -> void:\n"
                  "\tmutable var total: int = 0\n"
                  "\tfor i: int in 0..100000:\n"
                  "\t\tmutable var nodes: Node[] = "
                  "[Node { items: [], value: i }]\n"
                  "\t\tnodes[0].items = "
                  "[Box<Node> { value: nodes[0] }]\n"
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
