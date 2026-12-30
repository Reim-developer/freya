#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_tuple_literal_and_index(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, string) = (42, \"freya\")\n"
        "\tprint(pair.0)\n"
        "\tprint(pair.1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("42\nfreya\n", result.output);
}

static void test_one_element_and_nested(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE one: (integer,) = (7,)\n"
        "\tIMMUTABLE VALUE VARIABLE nested: ((integer, integer), string) = ((3, 4), \"x\")\n"
        "\tprint(one.0 + nested.0.1)\n"
        "\tprint(nested.1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("11\nx\n", result.output);
}

static void test_destructuring(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION divmod(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE (integer, integer):\n"
        "\tRETURN (a / b, a % b)\n"
        "END FUNCTION divmod\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tVARIABLE (IMMUTABLE VALUE q: integer, IMMUTABLE VALUE r: integer) = divmod(17, 5)\n"
        "\tVARIABLE (MUTABLE VALUE x: integer, _) = (1, \"drop\")\n"
        "\tBIND x + (q + r) TO x\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("6\n", result.output);
}

static void test_tuple_mutation_and_equality(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE point: (integer, integer) = (1, 2)\n"
        "\tBIND 10 TO point.0\n"
        "\tBIND point.1 + 20 TO point.1\n"
        "\tprint(point EQUAL (10, 22))\n"
        "\tprint(point NOT EQUAL (10, 21))\n"
        "\tprint((1, \"a\") IN ARRAY (0, \"b\"), (1, \"a\") END)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\ntrue\n", result.output);
}

static void test_tuple_in_containers(void) {
    RunResult result = run_source(
        "FROM std IMPORT typing\n"
        "PRIVATE STRUCTURE Entry:\n"
        "\tPUBLIC MUTABLE VALUE FIELD key: (string, integer)\n"
        "END STRUCTURE Entry\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE rows: ARRAY OF (integer, string) = ARRAY (1, \"a\"), (2, \"b\") END\n"
        "\tIMMUTABLE VALUE VARIABLE entry: Entry = NEW Entry(key: (\"k\", 9))\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, integer) = identity OF (integer, integer)((4, 5))\n"
        "\tprint(rows AT (1).1)\n"
        "\tprint(entry.key.1)\n"
        "\tprint(pair.0 + pair.1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("b\n9\n9\n", result.output);
}

static void test_tuple_cycle_collected(void) {
    /* A tuple inside an array that contains the array again forms a
       collectable cycle through tuple storage. */
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE items: ARRAY OF (integer, ARRAY OF (integer, integer)) = ARRAY END\n"
        "\titems.push((1, ARRAY END))\n"
        "\tprint(items AT (0).0)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
}

static void test_destructuring_arity_mismatch(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tVARIABLE (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer, IMMUTABLE VALUE c: integer) = (1, 2)\n"
        "\tprint(a + b + c)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "arity mismatch"));
}

static void test_destructuring_non_tuple(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tVARIABLE (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) = 42\n"
        "\tprint(a + b)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "destructuring requires a tuple"));
}

static void test_tuple_index_out_of_range(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, integer) = (1, 2)\n"
        "\tprint(pair.2)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "out of range"));
}

static void test_tuple_named_field_rejected(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, integer) = (1, 2)\n"
        "\tprint(pair.first)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "numeric index"));
}

static void test_tuple_type_mismatch(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, string) = (1, 2)\n"
        "\tprint(pair.0)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "expected"));
}

static void test_struct_tuple_self_containment(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD pair: (Node, integer)\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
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
