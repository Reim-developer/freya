#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_tuple_literal_and_index(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable pair: (integer, string) = (42, \"freya\")\n"
        "\tprint(pair.0)\n"
        "\tprint(pair.1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("42\nfreya\n", result.output);
}

static void test_one_element_and_nested(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable one: (integer,) = (7,)\n"
        "\tvariable nested: ((integer, integer), string) = ((3, 4), \"x\")\n"
        "\tprint(one.0 + nested.0.1)\n"
        "\tprint(nested.1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("11\nx\n", result.output);
}

static void test_destructuring(void) {
    RunResult result = run_source(
        "private function divmod(a: integer, b: integer) returns (integer, integer):\n"
        "\treturn (a / b, a % b)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable (q: integer, r: integer) = divmod(17, 5)\n"
        "\tmutable variable (x: integer, _) = (1, \"drop\")\n"
        "\tx += q + r\n"
        "\tprint(x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("6\n", result.output);
}

static void test_tuple_mutation_and_equality(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable point: (integer, integer) = (1, 2)\n"
        "\tpoint.0 = 10\n"
        "\tpoint.1 += 20\n"
        "\tprint(point == (10, 22))\n"
        "\tprint(point != (10, 21))\n"
        "\tprint((1, \"a\") in [(0, \"b\"), (1, \"a\")])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\ntrue\n", result.output);
}

static void test_tuple_in_containers(void) {
    RunResult result = run_source(
        "import std::typing from std as typing\n" "private structure Entry:\n"
        "\tpublic field key: (string, integer)\n"
        "end\n"
        "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
        "\treturn value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable rows: (integer, string)[] = [(1, \"a\"), (2, \"b\")]\n"
        "\tvariable entry: Entry = new Entry(key: (\"k\", 9))\n"
        "\tvariable pair: (integer, integer) = identity<(integer, integer)>((4, 5))\n"
        "\tprint(rows[1].1)\n"
        "\tprint(entry.key.1)\n"
        "\tprint(pair.0 + pair.1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("b\n9\n9\n", result.output);
}

static void test_tuple_cycle_collected(void) {
    /* A tuple inside an array that contains the array again forms a
       collectable cycle through tuple storage. */
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable items: (integer, (integer, integer)[])[] = []\n"
        "\titems.push((1, []))\n"
        "\tprint(items[0].0)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
}

static void test_destructuring_arity_mismatch(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable (a: integer, b: integer, c: integer) = (1, 2)\n"
        "\tprint(a + b + c)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "arity mismatch"));
}

static void test_destructuring_non_tuple(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable (a: integer, b: integer) = 42\n"
        "\tprint(a + b)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "destructuring requires a tuple"));
}

static void test_tuple_index_out_of_range(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable pair: (integer, integer) = (1, 2)\n"
        "\tprint(pair.2)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "out of range"));
}

static void test_tuple_named_field_rejected(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable pair: (integer, integer) = (1, 2)\n"
        "\tprint(pair.first)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "numeric index"));
}

static void test_tuple_type_mismatch(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable pair: (integer, string) = (1, 2)\n"
        "\tprint(pair.0)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "expected"));
}

static void test_struct_tuple_self_containment(void) {
    RunResult result = run_source(
        "private structure Node:\n"
        "\tpublic field pair: (Node, integer)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "contains itself"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_tuple_literal_and_index);
    RUN_TEST(test_one_element_and_nested);
    RUN_TEST(test_destructuring);
    RUN_TEST(test_tuple_mutation_and_equality);
    RUN_TEST(test_tuple_in_containers);
    RUN_TEST(test_tuple_cycle_collected);
    RUN_TEST(test_destructuring_arity_mismatch);
    RUN_TEST(test_destructuring_non_tuple);
    RUN_TEST(test_tuple_index_out_of_range);
    RUN_TEST(test_tuple_named_field_rejected);
    RUN_TEST(test_tuple_type_mismatch);
    RUN_TEST(test_struct_tuple_self_containment);
    return UNITY_END();
}
