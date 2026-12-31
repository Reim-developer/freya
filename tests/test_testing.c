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
    (void)freya_load_program_source(arena, "TEST.frey", source,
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
        freya_diag_print(&diags, "TEST.frey", capture);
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
        options.capabilities = FREYA_CAP_ALL;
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
        freya_diag_print(&diags, "TEST.frey", capture);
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
        "PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n * 2\n"
        "END FUNCTION double\n"
        "TEST \"doubles\":\n"
        "\tassert_eq(double(21), 42)\n"
        "END\n"
        "TEST \"strings\":\n"
        "\tassert_eq(\"fre\" + \"ya\", \"freya\")\n"
        "\tassert_ne(1, 2)\n"
        "\tassert_true(3 GREATER THAN 2)\n"
        "\tassert_false(3 LESS THAN 2)\n"
        "END\n"
        "TEST \"later\" skip:\n"
        "\tassert_eq(1, 2)\n"
        "END\n",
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
        "PRIVATE FUNCTION check_positive(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_eq(n, 1)\n"
        "END FUNCTION check_positive\n"
        "TEST \"fails in helper\":\n"
        "\tcheck_positive(2)\n"
        "END\n"
        "TEST \"still runs\":\n"
        "\tprint(\"alive\")\n"
        "\tassert_eq(2, 2)\n"
        "END\n"
        "TEST \"runtime error\":\n"
        "\tprint(1 / 0)\n"
        "END\n"
        "TEST \"after error\":\n"
        "\tassert_true(TRUE)\n"
        "END\n",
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
        strstr(diagnostics, "TEST.frey:2:"));
    TEST_ASSERT_NOT_NULL(strstr(
        diagnostics, "assert_eq failed: expected 1, got 2"));
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "division by zero"));
}

static void test_setup_and_teardown(void) {
    int statuses[4];
    char output[1024];
    char diagnostics[1024];
    size_t count = run_tests(
        "FROM std IMPORT random\n"
        "SETUP:\n"
        "\tprint(\"setup\")\n"
        "\trandom::seed(7)\n"
        "END\n"
        "TEARDOWN:\n"
        "\tprint(\"teardown\")\n"
        "END\n"
        "TEST \"seeded\":\n"
        "\tprint(random::integer(0, 1000000))\n"
        "END\n"
        "TEST \"seeded again\":\n"
        "\tprint(random::integer(0, 1000000))\n"
        "END\n",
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
            2, sscanf(output, "setup\n"
            	"%63s\n"
            	"teardown\n"
            	"setup\n"
            	"%63s\n"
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
        "SETUP:\n"
        "\tassert_eq(1, 2)\n"
        "END\n"
        "TEARDOWN:\n"
        "\tprint(\"teardown\")\n"
        "END\n"
        "TEST \"body\":\n"
        "\tprint(\"body\")\n"
        "END\n",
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
        "TEARDOWN:\n"
        "\tassert_true(FALSE, \"cleanup\")\n"
        "END\n"
        "TEST \"body\":\n"
        "\tassert_true(TRUE)\n"
        "END\n",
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
        "PRIVATE FUNCTION f(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN f(n + 1)\n"
        "END FUNCTION f\n"
        "TEST \"infinite recursion\":\n"
        "\tprint(f(0))\n"
        "END\n"
        "TEST \"next\":\n"
        "\tassert_eq(1, 1)\n"
        "END\n",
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
        "TEST \"exits\":\n"
        "\texit(3)\n"
        "END\n"
        "TEST \"next\":\n"
        "\tassert_eq(1, 1)\n"
        "END\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, count, diagnostics);
    TEST_ASSERT_EQUAL_INT(1, statuses[0]);
    TEST_ASSERT_EQUAL_INT(0, statuses[1]);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "TEST exited with code 3"));
}

static void test_assert_eq_structural_values(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE nested: ARRAY OF (ARRAY OF integer) = ARRAY ARRAY 1 END, ARRAY 2, 3 END END\n"
        "\tassert_eq(nested, ARRAY ARRAY 1 END, ARRAY 2, 3 END END)\n"
        "\tassert_eq(NEW Point(x: 1, y: 2), NEW Point(x: 1, y: 2))\n"
        "\tassert_eq((1, \"a\"), (1, \"a\"))\n"
        "\tassert_eq(Some(ARRAY 1 END), Some(ARRAY 1 END))\n"
        "\tassert_eq(Map OF string TO (ARRAY OF integer) { \"a\": ARRAY 1 END },\n"
        "\t\tMap OF string TO (ARRAY OF integer) { \"a\": ARRAY 1 END })\n"
        "\tassert_eq(Set OF integer { 2, 1 }, Set OF integer { 1, 2 })\n"
        "\tassert_eq(1..5, 1..5)\n"
        "\tassert_ne(NEW Point(x: 1, y: 2), NEW Point(x: 1, y: 3))\n"
        "\tprint(\"ok\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("ok\n", result.output);
}

static void test_assert_eq_failure_message_formats_values(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_eq(NEW Point(x: 1, y: 2), NEW Point(x: 1, y: 3),\n"
        "\t\t\"point\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "assert_eq failed: expected new Point(x: 1, y: 3), "
        "got new Point(x: 1, y: 2): point"));
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_eq(\"a\\nb\", \"c\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "assert_eq failed: expected \"c\", got \"a\\nb\""));
}

static void test_assert_eq_long_value_truncates(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_eq(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\", \"b\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "..."));
    TEST_ASSERT_NULL(strstr(result.diagnostics, ".1."));
}

static void test_assert_type_errors(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_eq(1, \"one\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "assert_eq requires"));
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
        "\tassert_eq(f, f)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "assert_eq requires"));
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert_true(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "assert_true condition"));
    result = run_source(
        "PRIVATE FUNCTION assert_eq(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tDO NOTHING\n"
        "END FUNCTION assert_eq\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tDO NOTHING\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "builtin"));
}

static void test_blocks_ignored_by_ordinary_run(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"main\")\n"
        "END FUNCTION main\n"
        "TEST \"broken and failing\":\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = \"nope\"\n"
        "\tassert_eq(1, 2)\n"
        "END\n"
        "SETUP:\n"
        "\tprint(\"setup\")\n"
        "END\n");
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
        "TEST \"broken\":\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = \"nope\"\n"
        "END\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "expected integer, found string"));
    /* Duplicate test names in one file. */
    count = run_tests(
        "TEST \"same\":\n"
        "\tDO NOTHING\n"
        "END\n"
        "TEST \"same\":\n"
        "\tDO NOTHING\n"
        "END\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "test 'same' is already declared"));
    /* Returning a value from a test. */
    count = run_tests(
        "TEST \"returns\":\n"
        "\tRETURN 1\n"
        "END\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "return"));
    /* Two setup blocks. */
    count = run_tests(
        "SETUP:\n"
        "\tDO NOTHING\n"
        "END\n"
        "SETUP:\n"
        "\tDO NOTHING\n"
        "END\n"
        "TEST \"x\":\n"
        "\tDO NOTHING\n"
        "END\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "only one SETUP block"));
    /* Empty test name. */
    count = run_tests(
        "TEST EMPTY STRING:\n"
        "\tDO NOTHING\n"
        "END\n",
        statuses, 2, output, sizeof output, diagnostics,
        sizeof diagnostics);
    TEST_ASSERT_EQUAL_UINT((size_t)-1, count);
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, "test name"));
}

static void test_identifiers_stay_ordinary(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION test(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE setup: integer = n + 1\n"
        "\tIMMUTABLE VALUE VARIABLE skip: integer = setup + 1\n"
        "\tRETURN skip\n"
        "END FUNCTION test\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(test(40))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}

static void test_generic_code_from_tests(void) {
    int statuses[2];
    char output[256];
    char diagnostics[1024];
    size_t count = run_tests(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "TEST \"generic\":\n"
        "\tassert_eq(identity OF integer(42), 42)\n"
        "\tassert_eq(identity OF string(\"x\"), \"x\")\n"
        "END\n",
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
