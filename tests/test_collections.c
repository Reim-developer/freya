#include "freya/gc.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_map_basics_and_order(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"b\": 2, \"a\": 1 }\n"
        "\tprint(len(m))\n"
        "\tprint(m.is_empty())\n"
        "\tprint(m.get(\"a\").value_or(0))\n"
        "\tprint(m.get(\"z\").is_none())\n"
        "\tprint(m AT \"b\")\n"
        "\tprint(m.contains(\"a\"))\n"
        "\tprint(m.contains_key(\"z\"))\n"
        "\tprint(\"a\" IN m)\n"
        "\tprint(m.insert(\"c\", 3).is_none())\n"
        "\tprint(m.insert(\"a\", 10).value_or(0))\n"
        "\tFOR IMMUTABLE VALUE entry: (string, integer) IN m:\n"
        "\t\tprint(entry.0)\n"
        "\t\tprint(entry.1)\n"
        "\tEND\n"
        "\tprint(m.keys() AT 0)\n"
        "\tprint(m.values() AT 1)\n"
        "\tprint(m.entries() AT (2).1)\n"
        "\tprint(m.remove(\"b\").value_or(0))\n"
        "\tprint(m.remove(\"b\").is_none())\n"
        "\tprint(m.keys() AT 0)\n"
        "\tm.insert(\"b\", 20)\n"
        "\tprint(m.keys() AT 2)\n"
        "\tm.clear()\n"
        "\tprint(len(m))\n"
        "\tprint(m.is_empty())\n"
        "END FUNCTION main\n",
        "2\nfalse\n1\ntrue\n2\ntrue\nfalse\ntrue\ntrue\n1\n"
        "b\n2\na\n10\nc\n3\nb\n10\n3\n2\ntrue\na\nb\n0\ntrue\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
    	"\tprint(m AT \"missing\")\n"
    	"END FUNCTION main\n",
                 "map key \"missing\" is not present");
}

static void test_set_basics_and_equality(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF integer = Set OF integer { 3, 1, 3 }\n"
        "\tprint(len(s))\n"
        "\tprint(s.add(2))\n"
        "\tprint(s.add(2))\n"
        "\tprint(s.contains(1))\n"
        "\tprint(4 IN s)\n"
        "\tFOR IMMUTABLE VALUE x: integer IN s:\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "\tprint(s.elements() AT 0)\n"
        "\tprint(s EQUAL Set OF integer { 1, 2, 3 })\n"
        "\tprint(s NOT EQUAL Set OF integer { 1, 2 })\n"
        "\tprint(s.remove(3))\n"
        "\tprint(s.remove(3))\n"
        "\tprint(len(s))\n"
        "END FUNCTION main\n",
        "2\ntrue\nfalse\ntrue\nfalse\n3\n1\n2\n3\ntrue\ntrue\n"
        "true\nfalse\n2\n");
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: Map OF string TO integer = Map OF string TO integer { \"x\": 1, \"y\": 2 }\n"
        "\tMUTABLE VALUE VARIABLE b: Map OF string TO integer = Map OF string TO integer { \"y\": 2, \"x\": 1 }\n"
        "\tprint(a EQUAL b)\n"
        "\tb.insert(\"x\", 9)\n"
        "\tprint(a EQUAL b)\n"
        "END FUNCTION main\n",
        "true\nfalse\n");
}

static void test_aliasing_and_snapshot(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE m: SHARED Map OF string TO integer = Map OF string TO integer { \"a\": 1 } AS SHARED Map OF string TO integer\n"
        "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO integer = m\n"
        "\talias.insert(\"b\", 2)\n"
        "\tprint(len(m))\n"
        "\tFOR IMMUTABLE VALUE entry: (string, integer) IN m:\n"
        "\t\tm.insert(\"c\", 3)\n"
        "\t\tprint(entry.0)\n"
        "\tEND\n"
        "\tprint(len(m))\n"
        "\tprint(m.keys().count())\n"
        "END FUNCTION main\n",
        "2\na\nb\n3\n3\n");
}

static void test_growth_and_key_types(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF integer TO integer = Map OF integer TO integer {}\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tm.insert(i, i * 2)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(len(m))\n"
        "\tprint(m AT 999)\n"
        "\tprint(m.get(500).value_or(0))\n"
        "\tprint(m.keys() AT 0)\n"
        "\tprint(m.keys() AT 999)\n"
        "\tIMMUTABLE VALUE VARIABLE t: Map OF (integer, string) TO boolean = Map OF (integer, string) TO boolean { (1, \"a\"): TRUE }\n"
        "\tprint(t.get((1, \"a\")).value_or(FALSE))\n"
        "\tIMMUTABLE VALUE VARIABLE o: Map OF (Maybe OF integer) TO string = Map OF (Maybe OF integer) TO string { Some(1): \"one\", None: \"none\" }\n"
        "\tprint(o.get(None).value_or(\"?\"))\n"
        "\tIMMUTABLE VALUE VARIABLE c: Set OF character = Set OF character { 'x', 'y' }\n"
        "\tprint('x' IN c)\n"
        "END FUNCTION main\n",
        "1000\n1998\n1000\n0\n999\ntrue\nnone\ntrue\n");
}

static void test_unhashable_keys_rejected(void) {
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE m: Map OF float TO integer = Map OF float TO integer {}\n"
    	"END FUNCTION main\n",
                 "not hashable");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE m: Map OF (ARRAY OF integer) TO integer = Map OF (ARRAY OF integer) TO integer {}\n"
    	"END FUNCTION main\n",
                 "not hashable");
    expect_error("PRIVATE STRUCTURE Point:\n"
    	"\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    	"END STRUCTURE Point\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE m: Map OF Point TO integer = Map OF Point TO integer {}\n"
    	"END FUNCTION main\n",
                 "not hashable");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE s: Set OF (Map OF string TO integer) = Set OF (Map OF string TO integer) {}\n"
    	"END FUNCTION main\n",
                 "not hashable");
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION first_key(IMMUTABLE VALUE m: Map OF T TO integer) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN len(m)\n"
        "END FUNCTION first_key\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "not hashable");
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "IMPLEMENT Hash FOR Point:\n"
        "\tPUBLIC FUNCTION hash(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE u64:\n"
        "\t\tRETURN 0u64\n"
        "\tEND FUNCTION hash\n"
        "END IMPLEMENT Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "cannot be implemented");
}

static void test_hash_bound_generic(void) {
    expect_output(
        "PRIVATE GENERIC FUNCTION count_keys(IMMUTABLE VALUE m: Map OF T TO integer) WHERE T: Hash RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN len(m)\n"
        "END FUNCTION count_keys\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(count_keys OF string(Map OF string TO integer { \"a\": 1 }))\n"
        "END FUNCTION main\n",
        "1\n");
}

static void test_map_cycle_churn_collected(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t collected_before = freya_gc_cycle_objects_collected();
    RunResult result = run_source(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD kids: SHARED Map OF string TO Node\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 2000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE node: Node = NEW Node(kids: Map OF string TO Node {} AS SHARED Map OF string TO Node)\n"
        "\t\tnode.kids.insert(\"self\", node)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(i)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2000\n", result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "map cycle objects leaked");
    TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() >
                     collected_before);
}

static void test_adapters_over_collections(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": 1, \"b\": 2 }\n"
        "\tprint(m.count())\n"
        "\tprint(m.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE e: (string, integer)) RETURNS IMMUTABLE VALUE integer THEN e.1).sum())\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF integer = Set OF integer { 1, 2, 3 }\n"
        "\tprint(s.filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x GREATER THAN 1).sum())\n"
        "END FUNCTION main\n",
        "2\n3\n5\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_map_basics_and_order);
    RUN_TEST(test_set_basics_and_equality);
    RUN_TEST(test_aliasing_and_snapshot);
    RUN_TEST(test_growth_and_key_types);
    RUN_TEST(test_unhashable_keys_rejected);
    RUN_TEST(test_hash_bound_generic);
    RUN_TEST(test_map_cycle_churn_collected);
    RUN_TEST(test_adapters_over_collections);
    return UNITY_END();
}
