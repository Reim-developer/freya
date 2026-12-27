#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "test_util.h"
#include "unity.h"
#include "freya/vm.h"

void setUp(void) {}
void tearDown(void) {}

/* Compiles source in test mode (tests included, no main required)
   and runs every compiled test in declaration order. Returns the
   test count, or (size_t)-1 when checking/compilation failed;
   diagnostics and per-test output land in the buffers. */
static size_t run_tests(const char *source, int *statuses,
                        size_t max_statuses, char *output,
                        size_t output_size, char *diagnostics,
                        size_t diagnostics_size) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    FreyaCheckOptions check_options;
    FreyaCompileOptions compile_options;
    FILE *capture;
    size_t count;
    size_t i;
    long size;
    output[0] = '\0';
    diagnostics[0] = '\0';
    freya_diag_init(&diags);
    memset(&parsed, 0, sizeof parsed);
    (void)freya_load_program_source(arena, "test.frey", source,
                                    strlen(source), &parsed.program,
                                    &diags);
    check_options.include_tests = 1;
    check_options.entry_tests_only = 0;
    check_options.require_main = 0;
    if (!freya_diag_has_errors(&diags)) {
        freya_check_with_options(arena, &parsed.program, &diags,
                                 check_options);
    }
    compile_options.include_tests = 1;
    compile_options.entry_tests_only = 0;
    compiled = freya_diag_has_errors(&diags)
                   ? NULL
                   : freya_compile_with_options(arena, &parsed.program,
                                                &diags,
                                                compile_options);
    if (compiled == NULL) {
        capture = tmpfile();
        freya_diag_print(&diags, "test.frey", capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < diagnostics_size - 1
                              ? (size_t)size
                              : diagnostics_size - 1;
            size_t got = fread(diagnostics, 1, want, capture);
            diagnostics[got] = '\0';
        }
        fclose(capture);
        freya_arena_free(arena);
        return (size_t)-1;
    }
    count = compiled->test_count;
    capture = tmpfile();
    for (i = 0; i < count && i < max_statuses; i++) {
        FreyaVmOptions options;

        memset(&options, 0, sizeof options);
        options.jit_enabled = 1;
        options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
        options.program_args = NULL;
        options.program_arg_count = 0;
        options.jit = freya_jit_interface();
        statuses[i] = compiled->tests[i].skip
                          ? -1
                          : freya_vm_run_test(arena, compiled, i,
                                              &diags, capture,
                                              options);
    }
    fflush(capture);
    size = ftell(capture);
    rewind(capture);
    if (size > 0) {
        size_t want = (size_t)size < output_size - 1
                          ? (size_t)size
                          : output_size - 1;
        size_t got = fread(output, 1, want, capture);
        output[got] = '\0';
    }
    fclose(capture);
    if (freya_diag_has_errors(&diags)) {
        capture = tmpfile();
        freya_diag_print(&diags, "test.frey", capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < diagnostics_size - 1
                              ? (size_t)size
                              : diagnostics_size - 1;
            size_t got = fread(diagnostics, 1, want, capture);
            diagnostics[got] = '\0';
        }
        fclose(capture);
    }
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return count;
}

static void test_blocks_run_without_main(void) {
    int statuses[4];
    char output[1024];
    char diagnostics[1024];
    size_t count = run_tests(
        "private function double(n: integer) returns integer:\n"
        "\treturn n * 2\n"
        "end\n"
        "test \"doubles\":\n"
        "\tassert_eq(double(21), 42)\n"
        "end\n"
        "test \"strings\":\n"
        "\tassert_eq(\"fre\" + \"ya\", \"freya\")\n"
        "\tassert_ne(1, 2)\n"
        "\tassert_true(3 > 2)\n"
        "\tassert_false(3 < 2)\n"
        "end\n"
        "test \"later\" skip:\n"
        "\tassert_eq(1, 2)\n"
        "end\n",
        statuses, 4, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(0, statuses[0]);
    TEST_ASSERT_EQUAL_INT(0, statuses[1]);
    TEST_ASSERT_EQUAL_INT(-1, statuses[2]);
}

static void test_failure_is_isolated_and_located(void) {
    int statuses[4];
    char output[1024];
    char diagnostics[2048];
    size_t count = run_tests(
        "private function check_positive(n: integer) returns void:\n"
        "\tassert_eq(n, 1)\n"
        "end\n"
        "test \"fails in helper\":\n"
        "\tcheck_positive(2)\n"
        "end\n"
        "test \"still runs\":\n"
        "\tprint(\"alive\")\n"
        "\tassert_eq(2, 2)\n"
        "end\n"
        "test \"runtime error\":\n"
        "\tprint(1 / 0)\n"
        "end\n"
        "test \"after error\":\n"
        "\tassert_true(true)\n"
        "end\n",
        statuses, 4, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(4, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(1, statuses[0]);
    TEST_ASSERT_EQUAL_INT(0, statuses[1]);
    TEST_ASSERT_EQUAL_INT(1, statuses[2]);
    TEST_ASSERT_EQUAL_INT(0, statuses[3]);
    TEST_ASSERT_EQUAL_STRING("alive\n", output);
    /* The helper's assert line is reported, not the call site. */
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "test.frey:2:"));
    TEST_ASSERT_NOT_NULL(strstr(
        diagnostics, "assert_eq failed: expected 1, got 2"));
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "division by zero"));
}

static void test_setup_and_teardown(void) {
    int statuses[4];
    char output[1024];
    char diagnostics[1024];
    size_t count = run_tests(
        "import std::random from std as random\n"
        "setup:\n"
        "\tprint(\"setup\")\n"
        "\trandom::seed(7)\n"
        "end\n"
        "teardown:\n"
        "\tprint(\"teardown\")\n"
        "end\n"
        "test \"seeded\":\n"
        "\tprint(random::integer(0, 1000000))\n"
        "end\n"
        "test \"seeded again\":\n"
        "\tprint(random::integer(0, 1000000))\n"
        "end\n",
        statuses, 4, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(0, statuses[0]);
    TEST_ASSERT_EQUAL_INT(0, statuses[1]);
    /* Setup reseeds before each test, so both draws match, and
       teardown runs after each. */
    {
        char first[64];
        char second[64];
        TEST_ASSERT_EQUAL_INT(
            2, sscanf(output, "setup\n%63s\nteardown\nsetup\n%63s\n"
                             "teardown\n",
                      first, second));
        TEST_ASSERT_EQUAL_STRING(first, second);
    }
}

static void test_setup_failure_skips_body_runs_teardown(void) {
    int statuses[2];
    char output[1024];
    char diagnostics[1024];
    size_t count = run_tests(
        "setup:\n"
        "\tassert_eq(1, 2)\n"
        "end\n"
        "teardown:\n"
        "\tprint(\"teardown\")\n"
        "end\n"
        "test \"body\":\n"
        "\tprint(\"body\")\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(1, statuses[0]);
    TEST_ASSERT_EQUAL_STRING("teardown\n", output);
}

static void test_teardown_failure_fails_passing_test(void) {
    int statuses[2];
    char output[1024];
    char diagnostics[1024];
    size_t count = run_tests(
        "teardown:\n"
        "\tassert_true(false, \"cleanup\")\n"
        "end\n"
        "test \"body\":\n"
        "\tassert_true(true)\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(1, statuses[0]);
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "cleanup"));
}

static void test_recursion_limit_does_not_abort_suite(void) {
    int statuses[2];
    char output[1024];
    char diagnostics[1024];
    size_t count = run_tests(
        "private function f(n: integer) returns integer:\n"
        "\treturn f(n + 1)\n"
        "end\n"
        "test \"infinite recursion\":\n"
        "\tprint(f(0))\n"
        "end\n"
        "test \"next\":\n"
        "\tassert_eq(1, 1)\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(1, statuses[0]);
    TEST_ASSERT_EQUAL_INT(0, statuses[1]);
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "recursion limit"));
}

static void test_exit_in_test_is_isolated(void) {
    int statuses[2];
    char output[1024];
    char diagnostics[1024];
    size_t count = run_tests(
        "test \"exits\":\n"
        "\texit(3)\n"
        "end\n"
        "test \"next\":\n"
        "\tassert_eq(1, 1)\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(1, statuses[0]);
    TEST_ASSERT_EQUAL_INT(0, statuses[1]);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "test exited with code 3"));
}

static void test_assert_eq_structural_values(void) {
    RunResult result = run_source(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable nested: integer[][] = [[1], [2, 3]]\n"
        "\tassert_eq(nested, [[1], [2, 3]])\n"
        "\tassert_eq(new Point(x: 1, y: 2), new Point(x: 1, y: 2))\n"
        "\tassert_eq((1, \"a\"), (1, \"a\"))\n"
        "\tassert_eq(Some([1]), Some([1]))\n"
        "\tassert_eq(Map<string, integer[]> { \"a\": [1] },\n"
        "\t\tMap<string, integer[]> { \"a\": [1] })\n"
        "\tassert_eq(Set<integer> { 2, 1 }, Set<integer> { 1, 2 })\n"
        "\tassert_eq(1..5, 1..5)\n"
        "\tassert_ne(new Point(x: 1, y: 2), new Point(x: 1, y: 3))\n"
        "\tprint(\"ok\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("ok\n", result.output);
}

static void test_assert_eq_failure_message_formats_values(void) {
    RunResult result = run_source(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tassert_eq(new Point(x: 1, y: 2), new Point(x: 1, y: 3),\n"
        "\t\t\"point\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "assert_eq failed: expected new Point(x: 1, y: 3), "
        "got new Point(x: 1, y: 2): point"));
    result = run_source(
        "private function main() returns void:\n"
        "\tassert_eq(\"a\\nb\", \"c\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "assert_eq failed: expected \"c\", got \"a\\nb\""));
}

static void test_assert_eq_long_value_truncates(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tassert_eq(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        " \"b\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "..."));
    TEST_ASSERT_NULL(strstr(result.diagnostics, ".1."));
}

static void test_assert_type_errors(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tassert_eq(1, \"one\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "assert_eq requires"));
    result = run_source(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = anonymous function (x: integer) returns integer => x\n"
        "\tassert_eq(f, f)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "assert_eq requires"));
    result = run_source(
        "private function main() returns void:\n"
        "\tassert_true(1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "assert_true condition"));
    result = run_source(
        "private function assert_eq(a: integer, b: integer) returns void:\n"
        "end\n"
        "private function main() returns void:\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "builtin"));
}

static void test_blocks_ignored_by_ordinary_run(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tprint(\"main\")\n"
        "end\n"
        "test \"broken and failing\":\n"
        "\tvariable x: integer = \"nope\"\n"
        "\tassert_eq(1, 2)\n"
        "end\n"
        "setup:\n"
        "\tprint(\"setup\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("main\n", result.output);
}

static void test_test_mode_diagnostics(void) {
    int statuses[2];
    char output[256];
    char diagnostics[2048];
    size_t count;
    /* Type error inside a test is reported, not a crash. */
    count = run_tests(
        "test \"broken\":\n"
        "\tvariable x: integer = \"nope\"\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "expected integer, found string"));
    /* Duplicate test names in one file. */
    count = run_tests(
        "test \"same\":\n"
        "end\n"
        "test \"same\":\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "test 'same' is already declared"));
    /* Returning a value from a test. */
    count = run_tests(
        "test \"returns\":\n"
        "\treturn 1\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "return"));
    /* Two setup blocks. */
    count = run_tests(
        "setup:\n"
        "end\n"
        "setup:\n"
        "end\n"
        "test \"x\":\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "only one setup block"));
    /* Empty test name. */
    count = run_tests(
        "test \"\":\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "test name"));
}

static void test_identifiers_stay_ordinary(void) {
    RunResult result = run_source(
        "private function test(n: integer) returns integer:\n"
        "\tvariable setup: integer = n + 1\n"
        "\tvariable skip: integer = setup + 1\n"
        "\treturn skip\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(test(40))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}

static void test_generic_code_from_tests(void) {
    int statuses[2];
    char output[256];
    char diagnostics[1024];
    size_t count = run_tests(
        "import std::typing from std as typing\n" "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
        "\treturn value\n"
        "end\n"
        "test \"generic\":\n"
        "\tassert_eq(identity<integer>(42), 42)\n"
        "\tassert_eq(identity<string>(\"x\"), \"x\")\n"
        "end\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(0, statuses[0]);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_blocks_run_without_main);
    RUN_TEST(test_failure_is_isolated_and_located);
    RUN_TEST(test_setup_and_teardown);
    RUN_TEST(test_setup_failure_skips_body_runs_teardown);
    RUN_TEST(test_teardown_failure_fails_passing_test);
    RUN_TEST(test_recursion_limit_does_not_abort_suite);
    RUN_TEST(test_exit_in_test_is_isolated);
    RUN_TEST(test_assert_eq_structural_values);
    RUN_TEST(test_assert_eq_failure_message_formats_values);
    RUN_TEST(test_assert_eq_long_value_truncates);
    RUN_TEST(test_assert_type_errors);
    RUN_TEST(test_blocks_ignored_by_ordinary_run);
    RUN_TEST(test_test_mode_diagnostics);
    RUN_TEST(test_identifiers_stay_ordinary);
    RUN_TEST(test_generic_code_from_tests);
    return UNITY_END();
}
