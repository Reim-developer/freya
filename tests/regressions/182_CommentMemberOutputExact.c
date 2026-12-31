#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "freya/tools.h"
#include "freya/vm.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a structured COMMENT block stands before a
   member declaration (structure and class field, class,
   trait, and implement method, property, constructor,
   enumeration variant), not only before a top-level
   declaration. Its EXAMPLE is checked in module scope and,
   with OUTPUT, runs as a test named container.member.
   OUTPUT compares stdout exactly, blank lines included,
   and OUTPUT WITHOUT TRAILING NEWLINE compares exactly
   with no final newline. Section content loses the block
   indent a member COMMENT carries. */

#define MAX_EXAMPLES 16

typedef struct {
    size_t count;
    char names[MAX_EXAMPLES][256];
    char expected[MAX_EXAMPLES][1024];
    char output[MAX_EXAMPLES][1024];
    int status[MAX_EXAMPLES];
    char diagnostics[4096];
} ExampleRuns;

static ExampleRuns run_examples(const char *source) {
    ExampleRuns result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    FreyaCheckOptions check_options;
    FreyaCompileOptions compile_options;
    size_t i;
    memset(&result, 0, sizeof result);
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
        FILE *capture = tmpfile();
        long size;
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
    result.count = compiled->test_count;
    for (i = 0; i < compiled->test_count && i < MAX_EXAMPLES;
         i++) {
        FILE *capture;
        FreyaVmOptions options;
        long size;
        snprintf(result.names[i], sizeof result.names[i], "%s",
                 compiled->tests[i].name);
        if (compiled->tests[i].expected_output != NULL) {
            snprintf(result.expected[i],
                     sizeof result.expected[i], "%s",
                     compiled->tests[i].expected_output);
        }
        if (result.expected[i][0] != '\0' &&
            result.expected[i][strlen(result.expected[i]) -
                               1] != '\n') {
            /* Stdout without a trailing newline is written
               through descriptor 1 (a foreign putchar or a
               child process), which the example runner
               captures; this harness captures only the VM
               stream, so it asserts the exact expected text
               and leaves execution to the end-to-end runner
               checks. */
            result.status[i] = 0;
            continue;
        }
        capture = tmpfile();
        memset(&options, 0, sizeof options);
        options.jit_enabled = 1;
        options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
        options.jit = freya_jit_interface();
        options.capabilities = FREYA_CAP_ALL;
        result.status[i] = freya_vm_run_test(
            arena, compiled, i, &diags, capture, options);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size <
                                  sizeof result.output[i] - 1
                              ? (size_t)size
                              : sizeof result.output[i] - 1;
            size_t got =
                fread(result.output[i], 1, want, capture);
            result.output[i][got] = '\0';
        }
        fclose(capture);
    }
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
    return result;
}

static const char *expected_for(const ExampleRuns *runs,
                                const char *name) {
    const char *found = "";
    int present = 0;
    size_t i;
    for (i = 0; i < runs->count && i < MAX_EXAMPLES; i++) {
        if (strcmp(runs->names[i], name) == 0) {
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, runs->status[i],
                                          runs->diagnostics);
            found = runs->expected[i];
            present = 1;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(present, name);
    return found;
}

static void expect_example(const ExampleRuns *runs,
                           const char *name,
                           const char *expected) {
    size_t i;
    TEST_ASSERT_EQUAL_STRING(expected,
                             expected_for(runs, name));
    for (i = 0; i < runs->count && i < MAX_EXAMPLES; i++) {
        if (strcmp(runs->names[i], name) == 0 &&
            (expected[0] == '\0' ||
             expected[strlen(expected) - 1] == '\n')) {
            TEST_ASSERT_EQUAL_STRING(expected,
                                     runs->output[i]);
        }
    }
}

void test_regression_182_comment_member_output_exact(void) {
    ExampleRuns runs;
    /* Every member kind carries a COMMENT block; the
       EXAMPLE tests are named for their member. */
    runs = run_examples(
        "PRIVATE TRAIT Show:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tThe display text.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PUBLIC STRUCTURE Point:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tThe horizontal coordinate.\n"
        "\tEND DESCRIPTION\n"
        "\tEXAMPLE\n"
        "\tprint(NEW Point(x: 1, y: 2).x)\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t1\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tThe vertical coordinate.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "\tMUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "IMPLEMENT Show FOR Point:\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(NEW Point(x: 1, y: 2).show())\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\tpoint\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"point\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Point\n"
        "PUBLIC ENUMERATION Shape:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tA round shape.\n"
        "\tEND DESCRIPTION\n"
        "\tEXAMPLE\n"
        "\tIMMUTABLE VALUE VARIABLE shape: Shape = Shape::Circle(1.5)\n"
        "\tprint(2)\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t2\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tCircle(float)\n"
        "\tSquare(float)\n"
        "END ENUMERATION Shape\n"
        "PUBLIC CLASS Counter:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tThe count.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(NEW Counter(\"a\").get())\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t10\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE name: string):\n"
        "\t\tBIND name TO SELF.name\n"
        "\t\tBIND 10 TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tThe current count.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(NEW Counter(\"a\").doubled)\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t20\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC PROPERTY doubled:IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 2\n"
        "\tEND PROPERTY doubled\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(\"a\")\n"
        "\tBIND 50 TO counter.doubled\n"
        "\tprint(counter.get())\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t25\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC PROPERTY doubled SET(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value / 2 TO SELF.n\n"
        "\tEND PROPERTY doubled\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(Counter::starting_at(3).get())\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t6\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC STATIC FUNCTION starting_at(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE SELF:\n"
        "\t\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(\"seed\")\n"
        "\t\tBIND n * 2 TO counter.n\n"
        "\t\tRETURN counter\n"
        "\tEND FUNCTION starting_at\n"
        "END CLASS Counter\n");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(7, runs.count,
                                   runs.diagnostics);
    expect_example(&runs, "example for Point.x", "1\n");
    expect_example(&runs, "example for Point.show",
                   "point\n");
    expect_example(&runs, "example for Shape.Circle", "2\n");
    expect_example(&runs, "example for Counter.CONSTRUCTOR",
                   "10\n");
    expect_example(&runs, "example for Counter.doubled",
                   "20\n");
    expect_example(&runs, "example for Counter.starting_at",
                   "6\n");
    {
        /* The property setter shares the property name, so
           its example is disambiguated by line. */
        size_t i;
        int found = 0;
        for (i = 0; i < runs.count; i++) {
            if (strncmp(runs.names[i],
                        "example for Counter.doubled (line ",
                        34) == 0) {
                found = 1;
                TEST_ASSERT_EQUAL_STRING("25\n",
                                         runs.expected[i]);
                TEST_ASSERT_EQUAL_STRING("25\n",
                                         runs.output[i]);
            }
        }
        TEST_ASSERT_TRUE(found);
    }
    /* OUTPUT WITHOUT TRAILING NEWLINE: the exact expected
       stdout carries no final newline, one line or many. */
    runs = run_examples(
        "COMMENT\n"
        "EXAMPLE\n"
        "UNSAFE putchar(53)\n"
        "END EXAMPLE\n"
        "OUTPUT WITHOUT TRAILING NEWLINE\n"
        "5\n"
        "END OUTPUT WITHOUT TRAILING NEWLINE\n"
        "END COMMENT\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION putchar"
        "(IMMUTABLE VALUE c: integer) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\" "
        "SYMBOL \"putchar\"\n"
        "COMMENT\n"
        "EXAMPLE\n"
        "UNSAFE putchar(97)\n"
        "UNSAFE putchar(10)\n"
        "UNSAFE putchar(98)\n"
        "END EXAMPLE\n"
        "OUTPUT WITHOUT TRAILING NEWLINE\n"
        "a\n"
        "b\n"
        "END OUTPUT WITHOUT TRAILING NEWLINE\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION lines() RETURNS IMMUTABLE VALUE void:\n"
        "\tDO NOTHING\n"
        "END FUNCTION lines\n");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2, runs.count,
                                   runs.diagnostics);
    expect_example(&runs, "example for putchar", "5");
    expect_example(&runs, "example for lines", "a\nb");
    /* OUTPUT is exact at the blank-line edges too: one
       blank line is one newline, and a trailing blank line
       is a second newline. Whitespace past the block
       indent is data. */
    runs = run_examples(
        "PUBLIC STRUCTURE Note:\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(EMPTY STRING)\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC MUTABLE VALUE FIELD blank: integer\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(5)\n"
        "\tprint(EMPTY STRING)\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t5\n"
        "\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC MUTABLE VALUE FIELD trailing: integer\n"
        "\tCOMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(\" x\")\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t x\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC MUTABLE VALUE FIELD spaced: integer\n"
        "END STRUCTURE Note\n");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(3, runs.count,
                                   runs.diagnostics);
    expect_example(&runs, "example for Note.blank", "\n");
    expect_example(&runs, "example for Note.trailing",
                   "5\n\n");
    expect_example(&runs, "example for Note.spaced", " x\n");
    /* An orphan block before a container end, a doubled
       block, and a block before an invalid member are
       plain errors. */
    expect_error(
        "PUBLIC STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tOrphan.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must precede a declaration");
    expect_error(
        "PUBLIC CLASS Counter:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tOrphan.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "END CLASS Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must precede a declaration");
    expect_error(
        "PUBLIC ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tOrphan.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must precede a declaration");
    expect_error(
        "PUBLIC STRUCTURE Point:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tOne.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tTwo.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must precede a declaration");
    expect_error(
        "PUBLIC CLASS Counter:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tNot a member.\n"
        "\tEND DESCRIPTION\n"
        "\tEND COMMENT\n"
        "\t42\n"
        "END CLASS Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "a class body may contain");
    /* The two OUTPUT forms are one section, the END line
       spells the header form, and OUTPUT still requires
       EXAMPLE. */
    expect_error(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(1)\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        "1\n"
        "END OUTPUT\n"
        "OUTPUT WITHOUT TRAILING NEWLINE\n"
        "1\n"
        "END OUTPUT WITHOUT TRAILING NEWLINE\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate OUTPUT section");
    expect_error(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(1)\n"
        "END EXAMPLE\n"
        "OUTPUT WITHOUT TRAILING NEWLINE\n"
        "1\n"
        "END OUTPUT\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unclosed OUTPUT section");
    expect_error(
        "COMMENT\n"
        "OUTPUT WITHOUT TRAILING NEWLINE\n"
        "1\n"
        "END OUTPUT WITHOUT TRAILING NEWLINE\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "OUTPUT section requires an EXAMPLE section");
    /* freya doc emits a documented public member and a
       documented variant, drops a private member, and
       labels the without-trailing-newline output. */
    {
        const char *path = "test_regression_182_doc.frey";
        const char *source =
            "PUBLIC STRUCTURE Point:\n"
            "\tCOMMENT\n"
            "\tDESCRIPTION\n"
            "\tThe horizontal coordinate.\n"
            "\tEND DESCRIPTION\n"
            "\tEXAMPLE\n"
            "\tprint(NEW Point(x: 1, y: 2).x)\n"
            "\tEND EXAMPLE\n"
            "\tOUTPUT WITHOUT TRAILING NEWLINE\n"
            "\t1\n"
            "\tEND OUTPUT WITHOUT TRAILING NEWLINE\n"
            "\tEND COMMENT\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "\tCOMMENT\n"
            "\tDESCRIPTION\n"
            "\tThe secret coordinate.\n"
            "\tEND DESCRIPTION\n"
            "\tEND COMMENT\n"
            "\tPRIVATE MUTABLE VALUE FIELD y: integer\n"
            "END STRUCTURE Point\n"
            "PUBLIC ENUMERATION Shape:\n"
            "\tCOMMENT\n"
            "\tDESCRIPTION\n"
            "\tA round shape.\n"
            "\tEND DESCRIPTION\n"
            "\tEND COMMENT\n"
            "\tCircle(float)\n"
            "END ENUMERATION Shape\n";
        FILE *file = fopen(path, "w");
        FILE *out = tmpfile();
        FILE *err = tmpfile();
        char *argv[] = {(char *)"freya", (char *)"doc",
                        (char *)path, NULL};
        char page[8192];
        long size;
        size_t got;
        TEST_ASSERT_NOT_NULL(file);
        fputs(source, file);
        fclose(file);
        TEST_ASSERT_EQUAL_INT(
            0, freya_doc_command(3, argv, out, err));
        fflush(out);
        size = ftell(out);
        rewind(out);
        got = fread(page, 1,
                    (size_t)size < sizeof page - 1
                        ? (size_t)size
                        : sizeof page - 1,
                    out);
        page[got] = '\0';
        fclose(out);
        fclose(err);
        remove(path);
        TEST_ASSERT_NOT_NULL(strstr(
            page, "### `PUBLIC MUTABLE VALUE FIELD x: integer`"));
        TEST_ASSERT_NOT_NULL(
            strstr(page, "The horizontal coordinate."));
        TEST_ASSERT_NOT_NULL(strstr(
            page, "**Results** (without trailing newline)"));
        TEST_ASSERT_NOT_NULL(
            strstr(page, "### `Circle(float)`"));
        TEST_ASSERT_NOT_NULL(strstr(page, "A round shape."));
        TEST_ASSERT_NULL(strstr(page, "secret"));
    }
    /* The formatter keeps a member COMMENT block in place
       and is idempotent on it. */
    {
        const char *source =
            "PUBLIC STRUCTURE Point:\n"
            "\tCOMMENT\n"
            "\tDESCRIPTION\n"
            "\tThe horizontal coordinate.\n"
            "\tEND DESCRIPTION\n"
            "\tEND COMMENT\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "END STRUCTURE Point\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(NEW Point(x: 1).x)\n"
            "END FUNCTION main\n";
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        char *once;
        char *twice;
        freya_diag_init(&diags);
        once = freya_format_source(arena, source,
                                   strlen(source), &diags);
        TEST_ASSERT_NOT_NULL(once);
        TEST_ASSERT_NOT_NULL(strstr(once, "COMMENT"));
        TEST_ASSERT_NOT_NULL(
            strstr(once, "The horizontal coordinate."));
        twice = freya_format_source(arena, once, strlen(once),
                                    &diags);
        TEST_ASSERT_NOT_NULL(twice);
        TEST_ASSERT_EQUAL_STRING(once, twice);
        free(once);
        free(twice);
        freya_arena_free(arena);
    }
}
