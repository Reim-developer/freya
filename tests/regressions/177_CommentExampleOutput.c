#include <stdio.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "freya/vm.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a COMMENT EXAMPLE with an OUTPUT section is
   an example test. The example runner (freya test) executes
   the example and compares its stdout exactly with the
   OUTPUT section, each OUTPUT line terminated by a newline;
   an empty OUTPUT section expects empty stdout. An example
   without OUTPUT is checked and never executed, as before.
   OUTPUT without EXAMPLE, a duplicate OUTPUT, and an
   unclosed OUTPUT are plain errors. */

typedef struct {
    size_t test_count;
    char name[256];
    char expected[1024];
    int has_expected;
    int status;
    char output[1024];
    char diagnostics[2048];
} ExampleRun;

static ExampleRun run_example_tests(const char *source) {
    ExampleRun result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    FreyaCheckOptions check_options;
    FreyaCompileOptions compile_options;
    FILE *capture;
    long size;
    memset(&result, 0, sizeof result);
    result.status = -1;
    freya_diag_init(&diags);
    memset(&parsed, 0, sizeof parsed);
    (void)freya_load_program_source(arena, "TEST.frey", source,
                                    strlen(source),
                                    &parsed.program, &diags);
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
                   : freya_compile_with_options(
                         arena, &parsed.program, &diags,
                         compile_options);
    if (compiled == NULL) {
        capture = tmpfile();
        freya_diag_print(&diags, "TEST.frey", capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size <
                                  sizeof result.diagnostics - 1
                              ? (size_t)size
                              : sizeof result.diagnostics - 1;
            size_t got =
                fread(result.diagnostics, 1, want, capture);
            result.diagnostics[got] = '\0';
        }
        fclose(capture);
        freya_arena_free(arena);
        return result;
    }
    result.test_count = compiled->test_count;
    if (compiled->test_count > 0) {
        FreyaVmOptions options;
        snprintf(result.name, sizeof result.name, "%s",
                 compiled->tests[0].name);
        if (compiled->tests[0].expected_output != NULL) {
            result.has_expected = 1;
            snprintf(result.expected, sizeof result.expected,
                     "%s", compiled->tests[0].expected_output);
        }
        capture = tmpfile();
        memset(&options, 0, sizeof options);
        options.jit_enabled = 1;
        options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
        options.jit = freya_jit_interface();
        options.capabilities = FREYA_CAP_ALL;
        result.status = freya_vm_run_test(arena, compiled, 0,
                                          &diags, capture,
                                          options);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size <
                                  sizeof result.output - 1
                              ? (size_t)size
                              : sizeof result.output - 1;
            size_t got = fread(result.output, 1, want, capture);
            result.output[got] = '\0';
        }
        fclose(capture);
    }
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return result;
}

void test_regression_177_comment_example_output(void) {
    ExampleRun run;
    /* Match: the example is a test named for its
       declaration, with the exact expected stdout. */
    run = run_example_tests(
        "COMMENT\n"
        "DESCRIPTION\n"
        "Adds two integers.\n"
        "END DESCRIPTION\n"
        "EXAMPLE\n"
        "print(add(2, 3))\n"
        "print(add(10, 20))\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        "5\n"
        "30\n"
        "END OUTPUT\n"
        "RETURNS\n"
        "The sum.\n"
        "END RETURNS\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, run.test_count,
                                   run.diagnostics);
    TEST_ASSERT_EQUAL_STRING("example for add", run.name);
    TEST_ASSERT_EQUAL_INT(1, run.has_expected);
    TEST_ASSERT_EQUAL_STRING("5\n30\n", run.expected);
    TEST_ASSERT_EQUAL_INT(0, run.status);
    TEST_ASSERT_EQUAL_STRING(run.expected, run.output);
    /* Empty OUTPUT expects empty stdout. */
    run = run_example_tests(
        "COMMENT\n"
        "EXAMPLE\n"
        "IMMUTABLE VALUE VARIABLE x: integer = add(2, 3)\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        "END OUTPUT\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, run.test_count,
                                   run.diagnostics);
    TEST_ASSERT_EQUAL_INT(1, run.has_expected);
    TEST_ASSERT_EQUAL_STRING("", run.expected);
    TEST_ASSERT_EQUAL_INT(0, run.status);
    TEST_ASSERT_EQUAL_STRING("", run.output);
    /* No OUTPUT: checked, never executed, not a test. */
    run = run_example_tests(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(add(2, 3))\n"
        "END EXAMPLE\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, run.test_count,
                                   run.diagnostics);
    /* Ordinary run never executes the example, OUTPUT or
       not; only main output appears. */
    expect_output(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(add(2, 3))\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        "5\n"
        "END OUTPUT\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(add(1, 2))\n"
        "END FUNCTION main\n",
        "3\n");
    /* OUTPUT without EXAMPLE. */
    expect_error(
        "COMMENT\n"
        "OUTPUT\n"
        "5\n"
        "END OUTPUT\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "OUTPUT section requires an EXAMPLE section");
    /* Duplicate OUTPUT. */
    expect_error(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(1)\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        "1\n"
        "END OUTPUT\n"
        "OUTPUT\n"
        "1\n"
        "END OUTPUT\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate OUTPUT section");
    /* Unclosed OUTPUT. */
    expect_error(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(1)\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        "1\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unclosed OUTPUT section");
}
