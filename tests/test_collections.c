#include "freya/gc.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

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
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void test_map_basics_and_order(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar m: Map<string, int> = Map<string, int> "
        "{ \"b\": 2, \"a\": 1 }\n"
        "\tprint(len(m))\n"
        "\tprint(m.is_empty())\n"
        "\tprint(m.get(\"a\").unwrap_or(0))\n"
        "\tprint(m.get(\"z\").is_none())\n"
        "\tprint(m[\"b\"])\n"
        "\tprint(m.contains(\"a\"))\n"
        "\tprint(m.contains_key(\"z\"))\n"
        "\tprint(\"a\" in m)\n"
        "\tprint(m.insert(\"c\", 3).is_none())\n"
        "\tprint(m.insert(\"a\", 10).unwrap_or(0))\n"
        "\tfor entry: (string, int) in m:\n"
        "\t\tprint(entry.0)\n"
        "\t\tprint(entry.1)\n"
        "\tend\n"
        "\tprint(m.keys()[0])\n"
        "\tprint(m.values()[1])\n"
        "\tprint(m.entries()[2].1)\n"
        "\tprint(m.remove(\"b\").unwrap_or(0))\n"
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
    expect_error("private function main() -> void:\n"
                 "\tvar m: Map<string, int> = Map<string, int> {}\n"
                 "\tprint(m[\"missing\"])\nend\n",
                 "map key \"missing\" is not present");
}

static void test_set_basics_and_equality(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar s: Set<int> = Set<int> { 3, 1, 3 }\n"
        "\tprint(len(s))\n"
        "\tprint(s.add(2))\n"
        "\tprint(s.add(2))\n"
        "\tprint(s.contains(1))\n"
        "\tprint(4 in s)\n"
        "\tfor x: int in s:\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "\tprint(s.elements()[0])\n"
        "\tprint(s == Set<int> { 1, 2, 3 })\n"
        "\tprint(s != Set<int> { 1, 2 })\n"
        "\tprint(s.remove(3))\n"
        "\tprint(s.remove(3))\n"
        "\tprint(len(s))\n"
        "end\n",
        "2\ntrue\nfalse\ntrue\nfalse\n3\n1\n2\n3\ntrue\ntrue\n"
        "true\nfalse\n2\n");
    expect_output(
        "private function main() -> void:\n"
        "\tvar a: Map<string, int> = Map<string, int> "
        "{ \"x\": 1, \"y\": 2 }\n"
        "\tvar b: Map<string, int> = Map<string, int> "
        "{ \"y\": 2, \"x\": 1 }\n"
        "\tprint(a == b)\n"
        "\tb.insert(\"x\", 9)\n"
        "\tprint(a == b)\n"
        "end\n",
        "true\nfalse\n");
}

static void test_aliasing_and_snapshot(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar m: Map<string, int> = Map<string, int> { \"a\": 1 }\n"
        "\tvar alias: Map<string, int> = m\n"
        "\talias.insert(\"b\", 2)\n"
        "\tprint(len(m))\n"
        "\tfor entry: (string, int) in m:\n"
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
        "private function main() -> void:\n"
        "\tvar m: Map<int, int> = Map<int, int> {}\n"
        "\tmutable var i: int = 0\n"
        "\twhile i < 1000:\n"
        "\t\tm.insert(i, i * 2)\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(len(m))\n"
        "\tprint(m[999])\n"
        "\tprint(m.get(500).unwrap_or(0))\n"
        "\tprint(m.keys()[0])\n"
        "\tprint(m.keys()[999])\n"
        "\tvar t: Map<(int, string), bool> = "
        "Map<(int, string), bool> { (1, \"a\"): true }\n"
        "\tprint(t.get((1, \"a\")).unwrap_or(false))\n"
        "\tvar o: Map<Option<int>, string> = "
        "Map<Option<int>, string> { Some(1): \"one\", None: \"none\" }\n"
        "\tprint(o.get(None).unwrap_or(\"?\"))\n"
        "\tvar c: Set<char> = Set<char> { 'x', 'y' }\n"
        "\tprint('x' in c)\n"
        "end\n",
        "1000\n1998\n1000\n0\n999\ntrue\nnone\ntrue\n");
}

static void test_unhashable_keys_rejected(void) {
    expect_error("private function main() -> void:\n"
                 "\tvar m: Map<float, int> = Map<float, int> {}\n"
                 "end\n",
                 "not hashable");
    expect_error("private function main() -> void:\n"
                 "\tvar m: Map<int[], int> = Map<int[], int> {}\n"
                 "end\n",
                 "not hashable");
    expect_error("private struct Point:\n\tpublic x: int\nend\n"
                 "private function main() -> void:\n"
                 "\tvar m: Map<Point, int> = Map<Point, int> {}\n"
                 "end\n",
                 "not hashable");
    expect_error("private function main() -> void:\n"
                 "\tvar s: Set<Map<string, int>> = "
                 "Set<Map<string, int>> {}\nend\n",
                 "not hashable");
    expect_error(
        "private function first_key<T>(m: Map<T, int>) -> int:\n"
        "\treturn len(m)\nend\n"
        "private function main() -> void:\n\tprint(1)\nend\n",
        "not hashable");
    expect_error(
        "private struct Point:\n\tpublic x: int\nend\n"
        "impl Hash for Point:\n"
        "\tpublic function hash(self: Point) -> u64:\n"
        "\t\treturn 0u64\n\tend\nend\n"
        "private function main() -> void:\n\tprint(1)\nend\n",
        "cannot be implemented");
}

static void test_hash_bound_generic(void) {
    expect_output(
        "private function count_keys<T: Hash>(m: Map<T, int>) -> int:\n"
        "\treturn len(m)\nend\n"
        "private function main() -> void:\n"
        "\tprint(count_keys<string>(Map<string, int> "
        "{ \"a\": 1 }))\n"
        "end\n",
        "1\n");
}

static void test_map_cycle_churn_collected(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t collected_before = freya_gc_cycle_objects_collected();
    RunResult result = run_source(
        "private struct Node:\n"
        "\tpublic kids: Map<string, Node>\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var i: int = 0\n"
        "\twhile i < 2000:\n"
        "\t\tvar node: Node = Node { kids: Map<string, Node> {} }\n"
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
        "private function main() -> void:\n"
        "\tvar m: Map<string, int> = Map<string, int> "
        "{ \"a\": 1, \"b\": 2 }\n"
        "\tprint(m.count())\n"
        "\tprint(m.map(anonymous function (e: (string, int)) -> int => e.1).sum())\n"
        "\tvar s: Set<int> = Set<int> { 1, 2, 3 }\n"
        "\tprint(s.filter(anonymous function (x: int) -> bool => x > 1).sum())\n"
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
