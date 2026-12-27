#include "freya/gc.h"
#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

/* Runs a program that must succeed with exact output, then asserts the
   live heap-object count returned to its pre-run baseline: nothing the
   program allocated may leak. */
static void expect_no_leak(const char *source, const char *output) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static void expect_error_no_leak(const char *source) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked on error path");
}

static void test_self_assignment(void) {
    expect_no_leak(
        "private structure Box:\n"
        "\tpublic field items: string[]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable s: string = \"fre\" + \"ya\"\n"
        "\ts = s\n"
        "\tmutable variable xs: string[] = [s, s]\n"
        "\txs = xs\n"
        "\txs[0] = xs[0]\n"
        "\txs[1] = xs[0]\n"
        "\tmutable variable box: Box = new Box(items: xs)\n"
        "\tbox = box\n"
        "\tbox.items = box.items\n"
        "\tprint(s)\n"
        "\tprint(xs[1])\n"
        "\tprint(box.items[0])\n"
        "end\n",
        "freya\nfreya\nfreya\n");
}

static void test_aliasing_overwrite(void) {
    expect_no_leak(
        "private function main() returns void:\n"
        "\tmutable variable a: string[] = [\"one\", \"two\"]\n"
        "\tmutable variable b: string[] = a\n"
        "\ta = b\n"
        "\tb[0] = a[1]\n"
        "\tprint(a[0])\n"
        "\tmutable variable s: string = \"x\" + \"y\"\n"
        "\tmutable variable t: string = s\n"
        "\ts = t\n"
        "\tprint(s)\n"
        "end\n",
        "two\nxy\n");
}

static void test_struct_copy_retains_fields(void) {
    expect_no_leak(
        "private structure Bag:\n"
        "\tpublic field name: string\n"
        "\tpublic field items: integer[]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable a: Bag = new Bag(name: \"a\" + \"b\", items: [1, 2])\n"
        "\tmutable variable b: Bag = a\n"
        "\tb.name = \"changed\"\n"
        "\tb.items[0] = 42\n"
        "\tprint(a.name)\n"
        "\tprint(a.items[0])\n"
        "\tprint(b.name)\n"
        "end\n",
        "ab\n42\nchanged\n");
}

static void test_function_return_and_argument_aliasing(void) {
    expect_no_leak(
        "private function make(n: integer) returns string[]:\n"
        "\tmutable variable xs: string[] = [\"v\", \"w\"]\n"
        "\tif n > 0:\n"
        "\t\treturn xs\n"
        "\tend\n"
        "\treturn [\"z\"]\n"
        "end\n"
        "private function poke(xs: string[]) returns void:\n"
        "\tmutable variable ys: string[] = xs\n"
        "\tys[0] = \"poked\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable a: string[] = make(1)\n"
        "\tpoke(a)\n"
        "\tprint(a[0])\n"
        "\tprint(make(0)[0])\n"
        "end\n",
        "poked\nz\n");
}

static void test_break_continue_release_locals(void) {
    expect_no_leak(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..100:\n"
        "\t\tvariable s: string = \"iter\" + \"ation\"\n"
        "\t\tvariable xs: string[] = [s, s]\n"
        "\t\tif i == 50:\n"
        "\t\t\tbreak\n"
        "\t\tend\n"
        "\t\tif i % 2 == 0:\n"
        "\t\t\tcontinue\n"
        "\t\tend\n"
        "\t\ttotal = total + len(xs[0])\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n",
        "225\n");
}

static void test_early_return_releases_locals(void) {
    expect_no_leak(
        "private function find(xs: string[], want: string) returns string:\n"
        "\tfor i: integer in 0..len(xs):\n"
        "\t\tvariable candidate: string = xs[i] + \"!\"\n"
        "\t\tif xs[i] == want:\n"
        "\t\t\treturn candidate\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn \"none\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(find([\"a\", \"b\", \"c\"], \"b\"))\n"
        "\tprint(find([\"a\"], \"z\"))\n"
        "end\n",
        "b!\nnone\n");
}

static void test_error_mid_expression_releases_temporaries(void) {
    expect_error_no_leak(
        "private function boom() returns string:\n"
        "\tvariable s: string = \"before\" + \"error\"\n"
        "\tprint(s)\n"
        "\tvariable xs: integer[] = [1]\n"
        "\tprint(xs[9])\n"
        "\treturn s\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable kept: string = \"kept\"\n"
        "\tvariable xs: string[] = [kept, boom(), \"never\"]\n"
        "\tprint(xs[0])\n"
        "end\n");
    expect_error_no_leak(
        "private function main() returns void:\n"
        "\tmutable variable xs: string[] = [\"old\"]\n"
        "\txs[9] = \"new\" + \"value\"\n"
        "\tprint(xs[0])\n"
        "end\n");
}

static void test_reassignment_churn_bounded(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t allocated_before = freya_runtime_total_allocations();
    RunResult result = run_source(
        "private structure Bag:\n"
        "\tpublic field name: string\n"
        "\tpublic field items: string[]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable bag: Bag = new Bag(name: \"\", items: [])\n"
        "\tfor i: integer in 0..200000:\n"
        "\t\tvariable s: string = \"fre\" + \"ya\"\n"
        "\t\tbag = new Bag(name: s, items: [s, s])\n"
        "\tend\n"
        "\tprint(bag.name)\n"
        "\tprint(len(bag.items))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("freya\n2\n", result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked in churn loop");
    /* The loop really allocated: bounded live count is the collector
       working, not the program avoiding allocation. */
    TEST_ASSERT_TRUE(freya_runtime_total_allocations() - allocated_before >
                     500000);
}

static void test_value_api_retain_release(void) {
    size_t baseline = freya_runtime_live_objects();
    FreyaValue s = freya_value_string("hello", 5);
    FreyaValue alias = freya_value_retain(s);
    FreyaValue array = freya_value_array(2);
    TEST_ASSERT_EQUAL_UINT(baseline + 2, freya_runtime_live_objects());
    array.array->items[0] = s;     /* ownership moves into the array */
    array.array->items[1] = alias; /* ownership moves into the array */
    freya_value_release(array);    /* releases both element references */
    TEST_ASSERT_EQUAL_UINT(baseline, freya_runtime_live_objects());
}

/* Reference cycles are constructible in Freya and are collected
   automatically: every shape below must return the live-object count
   to baseline with no user action. */
static void test_self_loop_cycle_collected(void) {
    size_t collected_before = freya_gc_cycle_objects_collected();
    expect_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable nodes: Node[] = [new Node(items: [], value: 7)]\n"
        "\tnodes[0].items = nodes\n"
        "\tprint(nodes[0].items[0].value)\n"
        "end\n",
        "7\n");
    TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() > collected_before);
}

static void test_two_node_and_disjoint_cycles_collected(void) {
    expect_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable a: Node[] = [new Node(items: [], value: 1)]\n"
        "\tmutable variable b: Node[] = [new Node(items: a, value: 2)]\n"
        "\ta[0].items = b\n"
        "\tprint(a[0].items[0].items[0].value)\n"
        "\tfor i: integer in 0..100:\n"
        "\t\tmutable variable c: Node[] = [new Node(items: [], value: i)]\n"
        "\t\tc[0].items = c\n"
        "\t\tmutable variable d: Node[] = [new Node(items: [], value: i)]\n"
        "\t\td[0].items = d\n"
        "\tend\n"
        "\tprint(\"done\")\n"
        "end\n",
        "1\ndone\n");
}

static void test_long_chain_cycle_collected(void) {
    /* A 10000-node chain whose tail points back to the head: the
       collector worklists are explicit, so chain length is not
       bounded by the C call stack. */
    expect_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable head: Node[] = [new Node(items: [], value: 0)]\n"
        "\tmutable variable tail: Node[] = head\n"
        "\tfor i: integer in 1..10000:\n"
        "\t\tmutable variable next: Node[] = [new Node(items: [], value: i)]\n"
        "\t\ttail[0].items = next\n"
        "\t\ttail = next\n"
        "\tend\n"
        "\ttail[0].items = head\n"
        "\tprint(head[0].items[0].value)\n"
        "end\n",
        "1\n");
}

static void test_cycle_with_hanging_tree_collected(void) {
    expect_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field tags: string[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable shared: string = \"shared\" + \"tag\"\n"
        "\tmutable variable nodes: Node[] = [new Node( items: [],"
        " tags: [shared, \"x\" + \"y\"], value: 3 )]\n"
        "\tnodes[0].items = nodes\n"
        "\tprint(nodes[0].tags[0])\n"
        "\tprint(shared)\n"
        "end\n",
        "sharedtag\nsharedtag\n");
}

static void test_reachable_cycle_survives_collection(void) {
    /* Threshold 1 collects on every possible root: the live cycle
       must survive with contents intact and stay mutable through
       aliases, while dropped cycles around it are reclaimed. */
    size_t previous = freya_gc_set_root_threshold(1);
    size_t collections_before = freya_gc_collections();
    expect_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable keep: Node[] = [new Node(items: [], value: 1)]\n"
        "\tkeep[0].items = keep\n"
        "\tmutable variable alias: Node[] = keep\n"
        "\tfor i: integer in 0..1000:\n"
        "\t\tmutable variable drop: Node[] = [new Node(items: [], value: i)]\n"
        "\t\tdrop[0].items = drop\n"
        "\t\tvariable s: string = \"churn\" + \"ing\"\n"
        "\t\tvariable xs: string[] = [s, s]\n"
        "\t\tif len(xs) == 99:\n"
        "\t\t\tprint(s)\n"
        "\t\tend\n"
        "\tend\n"
        "\talias[0].value = 42\n"
        "\tprint(keep[0].items[0].value)\n"
        "\tprint(keep[0].items[0].items[0].value)\n"
        "end\n",
        "42\n42\n");
    TEST_ASSERT_TRUE(freya_gc_collections() > collections_before);
    freya_gc_set_root_threshold(previous);
}

static void test_collection_mid_expression_temporaries(void) {
    /* Aggressive collection while expression temporaries hold the
       only references to parts of a live cycle. */
    size_t previous = freya_gc_set_root_threshold(1);
    expect_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function total(nodes: Node[]) returns integer:\n"
        "\treturn nodes[0].value + nodes[0].items[0].value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable keep: Node[] = [new Node(items: [], value: 5)]\n"
        "\tkeep[0].items = keep\n"
        "\tmutable variable many: Node[][] = [keep, keep, keep]\n"
        "\tprint(total(many[1]) + total(many[2]))\n"
        "\tprint([keep[0].value, keep[0].items[0].value][1])\n"
        "end\n",
        "20\n5\n");
    freya_gc_set_root_threshold(previous);
}

static void test_error_path_with_live_cycle(void) {
    expect_error_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable nodes: Node[] = [new Node(items: [], value: 1)]\n"
        "\tnodes[0].items = nodes\n"
        "\tvariable xs: integer[] = [1]\n"
        "\tprint(xs[9])\n"
        "end\n");
}

static void test_cycle_churn_bounded(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t collections_before = freya_gc_collections();
    RunResult result = run_source(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..200000:\n"
        "\t\tmutable variable nodes: Node[] = [new Node(items: [], value: i)]\n"
        "\t\tnodes[0].items = nodes\n"
        "\t\tvariable s: string = \"mixed\" + \"churn\"\n"
        "\t\ttotal = total + nodes[0].value + len(s)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "cycles leaked in churn loop");
    TEST_ASSERT_TRUE(freya_gc_collections() > collections_before);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_self_assignment);
    RUN_TEST(test_aliasing_overwrite);
    RUN_TEST(test_struct_copy_retains_fields);
    RUN_TEST(test_function_return_and_argument_aliasing);
    RUN_TEST(test_break_continue_release_locals);
    RUN_TEST(test_early_return_releases_locals);
    RUN_TEST(test_error_mid_expression_releases_temporaries);
    RUN_TEST(test_reassignment_churn_bounded);
    RUN_TEST(test_value_api_retain_release);
    RUN_TEST(test_self_loop_cycle_collected);
    RUN_TEST(test_two_node_and_disjoint_cycles_collected);
    RUN_TEST(test_long_chain_cycle_collected);
    RUN_TEST(test_cycle_with_hanging_tree_collected);
    RUN_TEST(test_reachable_cycle_survives_collection);
    RUN_TEST(test_collection_mid_expression_temporaries);
    RUN_TEST(test_error_path_with_live_cycle);
    RUN_TEST(test_cycle_churn_bounded);
    return UNITY_END();
}
