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
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF string\n"
        "END STRUCTURE Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE s: string = \"fre\" + \"ya\"\n"
        "\tBIND s TO s\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY s, s END\n"
        "\tBIND xs TO xs\n"
        "\tBIND xs AT 0 TO xs AT 0\n"
        "\tBIND xs AT 0 TO xs AT 1\n"
        "\tMUTABLE VALUE VARIABLE box: Box = NEW Box(items: xs)\n"
        "\tBIND box TO box\n"
        "\tBIND box.items TO box.items\n"
        "\tprint(s)\n"
        "\tprint(xs AT 1)\n"
        "\tprint(box.items AT 0)\n"
        "END FUNCTION main\n",
        "freya\nfreya\nfreya\n");
}

static void test_aliasing_overwrite(void) {
    expect_no_leak(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF string = ARRAY \"one\", \"two\" END AS SHARED ARRAY OF string\n"
        "\tMUTABLE VALUE VARIABLE b: SHARED ARRAY OF string = a\n"
        "\tBIND b TO a\n"
        "\tBIND a AT 1 TO b AT 0\n"
        "\tprint(a AT 0)\n"
        "\tMUTABLE VALUE VARIABLE s: string = \"x\" + \"y\"\n"
        "\tMUTABLE VALUE VARIABLE t: string = s\n"
        "\tBIND t TO s\n"
        "\tprint(s)\n"
        "END FUNCTION main\n",
        "two\nxy\n");
}

static void test_struct_copy_retains_fields(void) {
    expect_no_leak(
        "PRIVATE STRUCTURE Bag:\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF integer\n"
        "END STRUCTURE Bag\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: Bag = NEW Bag(name: \"a\" + \"b\", items: ARRAY 1, 2 END AS SHARED ARRAY OF integer)\n"
        "\tMUTABLE VALUE VARIABLE b: Bag = a\n"
        "\tBIND \"changed\" TO b.name\n"
        "\tBIND 42 TO b.items AT 0\n"
        "\tprint(a.name)\n"
        "\tprint(a.items AT 0)\n"
        "\tprint(b.name)\n"
        "END FUNCTION main\n",
        "ab\n42\nchanged\n");
}

static void test_function_return_and_argument_aliasing(void) {
    expect_no_leak(
        "PRIVATE FUNCTION make(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE SHARED ARRAY OF string:\n"
        "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF string = ARRAY \"v\", \"w\" END AS SHARED ARRAY OF string\n"
        "\tIF n GREATER THAN 0:\n"
        "\t\tRETURN xs\n"
        "\tEND\n"
        "\tRETURN ARRAY \"z\" END AS SHARED ARRAY OF string\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION poke(IMMUTABLE VALUE xs: SHARED ARRAY OF string) RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF string = xs\n"
        "\tBIND \"poked\" TO ys AT 0\n"
        "END FUNCTION poke\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF string = make(1)\n"
        "\tpoke(a)\n"
        "\tprint(a AT 0)\n"
        "\tprint(make(0) AT 0)\n"
        "END FUNCTION main\n",
        "poked\nz\n");
}

static void test_break_continue_release_locals(void) {
    expect_no_leak(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tIMMUTABLE VALUE VARIABLE s: string = \"iter\" + \"ation\"\n"
        "\t\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY s, s END\n"
        "\t\tIF i EQUAL 50:\n"
        "\t\t\tBREAK\n"
        "\t\tEND\n"
        "\t\tIF i % 2 EQUAL 0:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\t\tBIND total + len(xs AT 0) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "225\n");
}

static void test_early_return_releases_locals(void) {
    expect_no_leak(
        "PRIVATE FUNCTION find(IMMUTABLE VALUE xs: ARRAY OF string, IMMUTABLE VALUE want: string) RETURNS IMMUTABLE VALUE string:\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..len(xs):\n"
        "\t\tIMMUTABLE VALUE VARIABLE candidate: string = xs AT i + \"!\"\n"
        "\t\tIF xs AT i EQUAL want:\n"
        "\t\t\tRETURN candidate\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN \"none\"\n"
        "END FUNCTION find\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(find(ARRAY \"a\", \"b\", \"c\" END, \"b\"))\n"
        "\tprint(find(ARRAY \"a\" END, \"z\"))\n"
        "END FUNCTION main\n",
        "b!\nnone\n");
}

static void test_error_mid_expression_releases_temporaries(void) {
    expect_error_no_leak(
        "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE string:\n"
        "\tIMMUTABLE VALUE VARIABLE s: string = \"before\" + \"error\"\n"
        "\tprint(s)\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tprint(xs AT 9)\n"
        "\tRETURN s\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE kept: string = \"kept\"\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY kept, boom(), \"never\" END\n"
        "\tprint(xs AT 0)\n"
        "END FUNCTION main\n");
    expect_error_no_leak(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY \"old\" END\n"
        "\tBIND \"new\" + \"value\" TO xs AT 9\n"
        "\tprint(xs AT 0)\n"
        "END FUNCTION main\n");
}

static void test_reassignment_churn_bounded(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t allocated_before = freya_runtime_total_allocations();
    RunResult result = run_source(
        "PRIVATE STRUCTURE Bag:\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF string\n"
        "END STRUCTURE Bag\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE bag: Bag = NEW Bag(name: EMPTY STRING, items: ARRAY END)\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..200000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE s: string = \"fre\" + \"ya\"\n"
        "\t\tBIND NEW Bag(name: s, items: ARRAY s, s END) TO bag\n"
        "\tEND\n"
        "\tprint(bag.name)\n"
        "\tprint(len(bag.items))\n"
        "END FUNCTION main\n");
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
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 7) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tprint(nodes AT 0.items AT 0.value)\n"
        "END FUNCTION main\n",
        "7\n");
    TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() > collected_before);
}

static void test_two_node_and_disjoint_cycles_collected(void) {
    expect_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
        "\tMUTABLE VALUE VARIABLE b: SHARED ARRAY OF Node = ARRAY NEW Node(items: a, value: 2) END AS SHARED ARRAY OF Node\n"
        "\tBIND b TO a AT 0.items\n"
        "\tprint(a AT 0.items AT 0.items AT 0.value)\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tMUTABLE VALUE VARIABLE c: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND c TO c AT 0.items\n"
        "\t\tMUTABLE VALUE VARIABLE d: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND d TO d AT 0.items\n"
        "\tEND\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        "1\ndone\n");
}

static void test_long_chain_cycle_collected(void) {
    /* A 10000-node chain whose tail points back to the head: the
       collector worklists are explicit, so chain length is not
       bounded by the C call stack. */
    expect_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE head: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 0) END AS SHARED ARRAY OF Node\n"
        "\tMUTABLE VALUE VARIABLE tail: SHARED ARRAY OF Node = head\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 1..10000:\n"
        "\t\tMUTABLE VALUE VARIABLE next: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND next TO tail AT 0.items\n"
        "\t\tBIND next TO tail\n"
        "\tEND\n"
        "\tBIND head TO tail AT 0.items\n"
        "\tprint(head AT 0.items AT 0.value)\n"
        "END FUNCTION main\n",
        "1\n");
}

static void test_cycle_with_hanging_tree_collected(void) {
    expect_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD tags: ARRAY OF string\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE shared: string = \"shared\" + \"tag\"\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node( items: ARRAY END AS SHARED ARRAY OF Node, tags: ARRAY shared, \"x\" + \"y\" END, value: 3 ) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tprint(nodes AT 0.tags AT 0)\n"
        "\tprint(shared)\n"
        "END FUNCTION main\n",
        "sharedtag\nsharedtag\n");
}

static void test_reachable_cycle_survives_collection(void) {
    /* Threshold 1 collects on every possible root: the live cycle
       must survive with contents intact and stay mutable through
       aliases, while dropped cycles around it are reclaimed. */
    size_t previous = freya_gc_set_root_threshold(1);
    size_t collections_before = freya_gc_collections();
    expect_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE keep: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
        "\tBIND keep TO keep AT 0.items\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF Node = keep\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
        "\t\tMUTABLE VALUE VARIABLE drop: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND drop TO drop AT 0.items\n"
        "\t\tIMMUTABLE VALUE VARIABLE s: string = \"churn\" + \"ing\"\n"
        "\t\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY s, s END\n"
        "\t\tIF len(xs) EQUAL 99:\n"
        "\t\t\tprint(s)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tBIND 42 TO alias AT 0.value\n"
        "\tprint(keep AT 0.items AT 0.value)\n"
        "\tprint(keep AT 0.items AT 0.items AT 0.value)\n"
        "END FUNCTION main\n",
        "42\n42\n");
    TEST_ASSERT_TRUE(freya_gc_collections() > collections_before);
    freya_gc_set_root_threshold(previous);
}

static void test_collection_mid_expression_temporaries(void) {
    /* Aggressive collection while expression temporaries hold the
       only references to parts of a live cycle. */
    size_t previous = freya_gc_set_root_threshold(1);
    expect_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION total(IMMUTABLE VALUE nodes: SHARED ARRAY OF Node) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN nodes AT 0.value + nodes AT 0.items AT 0.value\n"
        "END FUNCTION total\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE keep: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 5) END AS SHARED ARRAY OF Node\n"
        "\tBIND keep TO keep AT 0.items\n"
        "\tMUTABLE VALUE VARIABLE many: ARRAY OF (SHARED ARRAY OF Node) = ARRAY keep, keep, keep END\n"
        "\tprint(total(many AT 1) + total(many AT 2))\n"
        "\tprint(ARRAY keep AT 0.value, keep AT 0.items AT 0.value END AT 1)\n"
        "END FUNCTION main\n",
        "20\n5\n");
    freya_gc_set_root_threshold(previous);
}

static void test_error_path_with_live_cycle(void) {
    expect_error_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tprint(xs AT 9)\n"
        "END FUNCTION main\n");
}

static void test_cycle_churn_bounded(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t collections_before = freya_gc_collections();
    RunResult result = run_source(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..200000:\n"
        "\t\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND nodes TO nodes AT 0.items\n"
        "\t\tIMMUTABLE VALUE VARIABLE s: string = \"mixed\" + \"churn\"\n"
        "\t\tBIND total + nodes AT 0.value + len(s) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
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
