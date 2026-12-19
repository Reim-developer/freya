#include "runtime/value.h"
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
        "struct Box:\n"
        "\titems: string[]\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar s: string = \"fre\" + \"ya\"\n"
        "\ts = s\n"
        "\tvar xs: string[] = [s, s]\n"
        "\txs = xs\n"
        "\txs[0] = xs[0]\n"
        "\txs[1] = xs[0]\n"
        "\tvar box: Box = Box { items: xs }\n"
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
        "function main() -> void:\n"
        "\tvar a: string[] = [\"one\", \"two\"]\n"
        "\tvar b: string[] = a\n"
        "\ta = b\n"
        "\tb[0] = a[1]\n"
        "\tprint(a[0])\n"
        "\tvar s: string = \"x\" + \"y\"\n"
        "\tvar t: string = s\n"
        "\ts = t\n"
        "\tprint(s)\n"
        "end\n",
        "two\nxy\n");
}

static void test_struct_copy_retains_fields(void) {
    expect_no_leak(
        "struct Bag:\n"
        "\tname: string\n"
        "\titems: int[]\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar a: Bag = Bag { name: \"a\" + \"b\", items: [1, 2] }\n"
        "\tvar b: Bag = a\n"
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
        "function make(n: int) -> string[]:\n"
        "\tvar xs: string[] = [\"v\", \"w\"]\n"
        "\tif n > 0:\n"
        "\t\treturn xs\n"
        "\tend\n"
        "\treturn [\"z\"]\n"
        "end\n"
        "function poke(xs: string[]) -> void:\n"
        "\tvar ys: string[] = xs\n"
        "\tys[0] = \"poked\"\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar a: string[] = make(1)\n"
        "\tpoke(a)\n"
        "\tprint(a[0])\n"
        "\tprint(make(0)[0])\n"
        "end\n",
        "poked\nz\n");
}

static void test_break_continue_release_locals(void) {
    expect_no_leak(
        "function main() -> void:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..100:\n"
        "\t\tlet s: string = \"iter\" + \"ation\"\n"
        "\t\tlet xs: string[] = [s, s]\n"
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
        "function find(xs: string[], want: string) -> string:\n"
        "\tfor i: int in 0..len(xs):\n"
        "\t\tlet candidate: string = xs[i] + \"!\"\n"
        "\t\tif xs[i] == want:\n"
        "\t\t\treturn candidate\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn \"none\"\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(find([\"a\", \"b\", \"c\"], \"b\"))\n"
        "\tprint(find([\"a\"], \"z\"))\n"
        "end\n",
        "b!\nnone\n");
}

static void test_error_mid_expression_releases_temporaries(void) {
    expect_error_no_leak(
        "function boom() -> string:\n"
        "\tlet s: string = \"before\" + \"error\"\n"
        "\tprint(s)\n"
        "\tlet xs: int[] = [1]\n"
        "\tprint(xs[9])\n"
        "\treturn s\n"
        "end\n"
        "function main() -> void:\n"
        "\tlet kept: string = \"kept\"\n"
        "\tlet xs: string[] = [kept, boom(), \"never\"]\n"
        "\tprint(xs[0])\n"
        "end\n");
    expect_error_no_leak(
        "function main() -> void:\n"
        "\tvar xs: string[] = [\"old\"]\n"
        "\txs[9] = \"new\" + \"value\"\n"
        "\tprint(xs[0])\n"
        "end\n");
}

static void test_reassignment_churn_bounded(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t allocated_before = freya_runtime_total_allocations();
    RunResult result = run_source(
        "struct Bag:\n"
        "\tname: string\n"
        "\titems: string[]\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar bag: Bag = Bag { name: \"\", items: [] }\n"
        "\tfor i: int in 0..200000:\n"
        "\t\tlet s: string = \"fre\" + \"ya\"\n"
        "\t\tbag = Bag { name: s, items: [s, s] }\n"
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

/* A reference cycle is constructible in Freya: a struct holding an
   array of itself, stored into that same array. The type checker
   accepts it (checked here without running), and reference counting
   alone cannot reclaim it. The C-level half builds the same cycle,
   shows the objects survive releasing every external reference, then
   breaks the cycle by hand so the test process itself stays
   leak-clean; a Freya program has no handle left to do that, so the
   cycle leaks until process exit. */
static void test_cycle_is_constructible_and_leaks(void) {
    const char *source =
        "struct Node:\n"
        "\titems: Node[]\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar nodes: Node[] = [Node { items: [] }]\n"
        "\tnodes[0].items = nodes\n"
        "end\n";
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaStructDecl decl;
    FreyaStructField field;
    FreyaValue array;
    FreyaValue node;
    FreyaValue *field_slot;
    size_t baseline;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "cycle program must type-check");
    freya_arena_free(arena);

    memset(&decl, 0, sizeof decl);
    memset(&field, 0, sizeof field);
    decl.name = "Node";
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    arena = freya_arena_new();
    FREYA_VEC_PUSH(arena, &decl.fields, FreyaStructField, field);
    baseline = freya_runtime_live_objects();
    array = freya_value_array(1);
    node = freya_value_struct(&decl);
    node.struct_fields[0] = freya_value_retain(array);
    array.array->items[0] = node; /* ownership moves into the array */
    freya_value_release(array);   /* external reference gone */
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline + 2, freya_runtime_live_objects(),
        "cycle must survive: array plus struct field array");
    /* Break the cycle by hand: clear the struct field, then release
       the reference it held. */
    field_slot = &array.array->items[0].struct_fields[0];
    {
        FreyaValue held = *field_slot;
        *field_slot = freya_value_void();
        freya_value_release(held);
    }
    TEST_ASSERT_EQUAL_UINT(baseline, freya_runtime_live_objects());
    freya_arena_free(arena);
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
    RUN_TEST(test_cycle_is_constructible_and_leaks);
    return UNITY_END();
}
