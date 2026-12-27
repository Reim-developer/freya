#include "freya/gc.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_map_basics_and_order(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable m: Map<string, integer> = Map<string, integer> "
        "{ \"b\": 2, \"a\": 1 }\n"
        "\tprint(len(m))\n"
        "\tprint(m.is_empty())\n"
        "\tprint(m.get(\"a\").value_or(0))\n"
        "\tprint(m.get(\"z\").is_none())\n"
        "\tprint(m[\"b\"])\n"
        "\tprint(m.contains(\"a\"))\n"
        "\tprint(m.contains_key(\"z\"))\n"
        "\tprint(\"a\" in m)\n"
        "\tprint(m.insert(\"c\", 3).is_none())\n"
        "\tprint(m.insert(\"a\", 10).value_or(0))\n"
        "\tfor entry: (string, integer) in m:\n"
        "\t\tprint(entry.0)\n"
        "\t\tprint(entry.1)\n"
        "\tend\n"
        "\tprint(m.keys()[0])\n"
        "\tprint(m.values()[1])\n"
        "\tprint(m.entries()[2].1)\n"
        "\tprint(m.remove(\"b\").value_or(0))\n"
        "\tprint(m.remove(\"b\").is_none())\n"
        "\tprint(m.keys()[0])\n"
        "\tm.insert(\"b\", 20)\n"
        "\tprint(m.keys()[2])\n"
        "\tm.clear()\n"
        "\tprint(len(m))\n"
        "\tprint(m.is_empty())\n"
        "end\n",
        "2\nfalse\n1\ntrue\n2\ntrue\nfalse\ntrue\ntrue\n1\n"
        "b\n2\na\n10\nc\n3\nb\n10\n3\n2\ntrue\na\nb\n0\ntrue\n");
    expect_error("private function main() returns void:\n"
                 "\tvariable m: Map<string, integer> = Map<string, integer> {}\n"
                 "\tprint(m[\"missing\"])\nend\n",
                 "map key \"missing\" is not present");
}

static void test_set_basics_and_equality(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable s: Set<integer> = Set<integer> { 3, 1, 3 }\n"
        "\tprint(len(s))\n"
        "\tprint(s.add(2))\n"
        "\tprint(s.add(2))\n"
        "\tprint(s.contains(1))\n"
        "\tprint(4 in s)\n"
        "\tfor x: integer in s:\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "\tprint(s.elements()[0])\n"
        "\tprint(s == Set<integer> { 1, 2, 3 })\n"
        "\tprint(s != Set<integer> { 1, 2 })\n"
        "\tprint(s.remove(3))\n"
        "\tprint(s.remove(3))\n"
        "\tprint(len(s))\n"
        "end\n",
        "2\ntrue\nfalse\ntrue\nfalse\n3\n1\n2\n3\ntrue\ntrue\n"
        "true\nfalse\n2\n");
    expect_output(
        "private function main() returns void:\n"
        "\tvariable a: Map<string, integer> = Map<string, integer> "
        "{ \"x\": 1, \"y\": 2 }\n"
        "\tvariable b: Map<string, integer> = Map<string, integer> "
        "{ \"y\": 2, \"x\": 1 }\n"
        "\tprint(a == b)\n"
        "\tb.insert(\"x\", 9)\n"
        "\tprint(a == b)\n"
        "end\n",
        "true\nfalse\n");
}

static void test_aliasing_and_snapshot(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable m: Map<string, integer> = Map<string, integer> { \"a\": 1 }\n"
        "\tvariable alias: Map<string, integer> = m\n"
        "\talias.insert(\"b\", 2)\n"
        "\tprint(len(m))\n"
        "\tfor entry: (string, integer) in m:\n"
        "\t\tm.insert(\"c\", 3)\n"
        "\t\tprint(entry.0)\n"
        "\tend\n"
        "\tprint(len(m))\n"
        "\tprint(m.keys().count())\n"
        "end\n",
        "2\na\nb\n3\n3\n");
}

static void test_growth_and_key_types(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable m: Map<integer, integer> = Map<integer, integer> {}\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 1000:\n"
        "\t\tm.insert(i, i * 2)\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(len(m))\n"
        "\tprint(m[999])\n"
        "\tprint(m.get(500).value_or(0))\n"
        "\tprint(m.keys()[0])\n"
        "\tprint(m.keys()[999])\n"
        "\tvariable t: Map<(integer, string), boolean> = "
        "Map<(integer, string), boolean> { (1, \"a\"): true }\n"
        "\tprint(t.get((1, \"a\")).value_or(false))\n"
        "\tvariable o: Map<Option<integer>, string> = "
        "Map<Option<integer>, string> { Some(1): \"one\", None: \"none\" }\n"
        "\tprint(o.get(None).value_or(\"?\"))\n"
        "\tvariable c: Set<character> = Set<character> { 'x', 'y' }\n"
        "\tprint('x' in c)\n"
        "end\n",
        "1000\n1998\n1000\n0\n999\ntrue\nnone\ntrue\n");
}

static void test_unhashable_keys_rejected(void) {
    expect_error("private function main() returns void:\n"
                 "\tvariable m: Map<float, integer> = Map<float, integer> {}\n"
                 "end\n",
                 "not hashable");
    expect_error("private function main() returns void:\n"
                 "\tvariable m: Map<integer[], integer> = Map<integer[], integer> {}\n"
                 "end\n",
                 "not hashable");
    expect_error("private structure Point:\n\tpublic field x: integer\nend\n"
                 "private function main() returns void:\n"
                 "\tvariable m: Map<Point, integer> = Map<Point, integer> {}\n"
                 "end\n",
                 "not hashable");
    expect_error("private function main() returns void:\n"
                 "\tvariable s: Set<Map<string, integer>> = "
                 "Set<Map<string, integer>> {}\nend\n",
                 "not hashable");
    expect_error(
        "import std::typing from std as typing\n" "private generic function first_key(m: Map<T, integer>) where T: typing::AnyType returns integer:\n"
        "\treturn len(m)\nend\n"
        "private function main() returns void:\n\tprint(1)\nend\n",
        "not hashable");
    expect_error(
        "private structure Point:\n\tpublic field x: integer\nend\n"
        "implement Hash for Point:\n"
        "\tpublic function hash(self: Point) returns u64:\n"
        "\t\treturn 0u64\n\tend\nend\n"
        "private function main() returns void:\n\tprint(1)\nend\n",
        "cannot be implemented");
}

static void test_hash_bound_generic(void) {
    expect_output(
        "private generic function count_keys(m: Map<T, integer>) where T: Hash returns integer:\n"
        "\treturn len(m)\nend\n"
        "private function main() returns void:\n"
        "\tprint(count_keys<string>(Map<string, integer> "
        "{ \"a\": 1 }))\n"
        "end\n",
        "1\n");
}

static void test_map_cycle_churn_collected(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t collected_before = freya_gc_cycle_objects_collected();
    RunResult result = run_source(
        "private structure Node:\n"
        "\tpublic field kids: Map<string, Node>\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 2000:\n"
        "\t\tvariable node: Node = new Node(kids: Map<string, Node> {})\n"
        "\t\tnode.kids.insert(\"self\", node)\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(i)\n"
        "end\n");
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
        "private function main() returns void:\n"
        "\tvariable m: Map<string, integer> = Map<string, integer> "
        "{ \"a\": 1, \"b\": 2 }\n"
        "\tprint(m.count())\n"
        "\tprint(m.map(anonymous function (e: (string, integer)) returns integer => e.1).sum())\n"
        "\tvariable s: Set<integer> = Set<integer> { 1, 2, 3 }\n"
        "\tprint(s.filter(anonymous function (x: integer) returns boolean => x > 1).sum())\n"
        "end\n",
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
