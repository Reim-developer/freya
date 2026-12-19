#include <stdlib.h>
#include <string.h>

#include "freya/tools.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static char *format(const char *source) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    char *formatted;
    freya_diag_init(&diags);
    formatted =
        freya_format_source(arena, source, strlen(source), &diags);
    TEST_ASSERT_NOT_NULL(formatted);
    freya_arena_free(arena);
    return formatted;
}

static void expect_format(const char *source, const char *expected) {
    char *formatted = format(source);
    char *again;
    TEST_ASSERT_EQUAL_STRING(expected, formatted);
    /* Idempotent: formatting the output returns it unchanged. */
    again = format(formatted);
    TEST_ASSERT_EQUAL_STRING(formatted, again);
    free(again);
    free(formatted);
}

static void test_format_indentation_and_spacing(void) {
    expect_format(
        "function main( )->void:\n"
        "var total:int=0\n"
        "for i:int in 0..10:\n"
        "if i%2==0:\n"
        "total+=i\n"
        "else:\n"
        "total-=1\n"
        "end\n"
        "end\n"
        "print(total)\n"
        "end\n",
        "function main() -> void:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..10:\n"
        "\t\tif i % 2 == 0:\n"
        "\t\t\ttotal += i\n"
        "\t\telse:\n"
        "\t\t\ttotal -= 1\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n");
}

static void test_format_comments_and_blank_lines(void) {
    expect_format(
        "# header\n"
        "\n"
        "\n"
        "function main() -> void: # entry\n"
        "        # body comment\n"
        "        print(1)   # trailing\n"
        "end\n"
        "# footer\n",
        "# header\n"
        "\n"
        "function main() -> void:  # entry\n"
        "\t# body comment\n"
        "\tprint(1)  # trailing\n"
        "end\n"
        "# footer\n");
}

static void test_format_generics_and_comparisons(void) {
    expect_format(
        "function main() -> void:\n"
        "\tvar values: Map < string , int > = Map::new()\n"
        "\tvar nested: Iterator < Iterator < int > > = "
        "repeat<int>(1).map(fn(x: int) -> int: x)\n"
        "\tif len(values) > 0 and 1 < 2:\n"
        "\t\tprint(values)\n"
        "\tend\n"
        "end\n",
        "function main() -> void:\n"
        "\tvar values: Map<string, int> = Map::new()\n"
        "\tvar nested: Iterator<Iterator<int>> = "
        "repeat<int>(1).map(fn(x: int) -> int: x)\n"
        "\tif len(values) > 0 and 1 < 2:\n"
        "\t\tprint(values)\n"
        "\tend\n"
        "end\n");
}

static void test_format_literals_unchanged(void) {
    expect_format(
        "function main() -> void:\n"
        "\tprint(\"a {1 + 2} b\")\n"
        "\tprint(31)\n"
        "\tprint(- 3)\n"
        "\tprint(not true)\n"
        "end\n",
        "function main() -> void:\n"
        "\tprint(\"a {1 + 2} b\")\n"
        "\tprint(31)\n"
        "\tprint(-3)\n"
        "\tprint(not true)\n"
        "end\n");
}

/* Formatting a program must not change what it does. */
static void test_format_preserves_behavior(void) {
    const char *source =
        "struct Point:\n"
        "x:int\n"
        "y:int\n"
        "end\n"
        "function main()->void:\n"
        "var p:Point=Point{x:1,y:2}\n"
        "print(match p { Point { x: 1, y } => y, Point { x, .. } => x })\n"
        "end\n";
    char *formatted = format(source);
    RunResult before = run_source(source);
    RunResult after = run_source(formatted);
    TEST_ASSERT_EQUAL_INT(0, before.status);
    TEST_ASSERT_EQUAL_INT(before.status, after.status);
    TEST_ASSERT_EQUAL_STRING(before.output, after.output);
    free(formatted);
}


static void expect_repl(const char *input, const char *expected_out,
                        const char *expected_err_part) {
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    char buffer[4096];
    size_t got;
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    fputs(input, in);
    rewind(in);
    TEST_ASSERT_EQUAL_INT(0, freya_repl_command(in, out, err));
    fflush(out);
    rewind(out);
    got = fread(buffer, 1, sizeof buffer - 1, out);
    buffer[got] = '\0';
    TEST_ASSERT_EQUAL_STRING(expected_out, buffer);
    fflush(err);
    rewind(err);
    got = fread(buffer, 1, sizeof buffer - 1, err);
    buffer[got] = '\0';
    if (expected_err_part == NULL) {
        TEST_ASSERT_EQUAL_STRING("", buffer);
    } else {
        TEST_ASSERT_NOT_NULL(strstr(buffer, expected_err_part));
    }
    fclose(in);
    fclose(out);
    fclose(err);
}

static void test_repl_persistent_bindings_and_multiline(void) {
    expect_repl("let x: int = 40\n"
                "x + 2\n"
                "function double(n: int) -> int:\n"
                "\treturn n * 2\n"
                "end\n"
                "double(x)\n"
                "var total: int = 0\n"
                "for i: int in 0..5:\n"
                "\ttotal += i\n"
                "end\n"
                "total\n",
                "42\n80\n10\n", NULL);
}

static void test_repl_errors_do_not_commit(void) {
    expect_repl("let x: int = \"no\"\n"
                "1 / 0\n"
                "2 + 3\n",
                "5\n", "error");
}


static void test_debug_breakpoint_step_locals(void) {
    const char *path = "test_debug_fixture.frey";
    FILE *fixture = fopen(path, "wb");
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    char buffer[4096];
    size_t got;
    TEST_ASSERT_NOT_NULL(fixture);
    fputs("function add(a: int, b: int) -> int:\n"
          "\tvar sum: int = a + b\n"
          "\treturn sum\n"
          "end\n"
          "function main() -> void:\n"
          "\tvar total: int = add(20, 22)\n"
          "\tprint(total)\n"
          "end\n",
          fixture);
    fclose(fixture);
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    fputs("break 3\ncontinue\nlocals\nprint 2\ncontinue\n", in);
    rewind(in);
    TEST_ASSERT_EQUAL_INT(0, freya_debug_command(path, in, out, err));
    fflush(out);
    rewind(out);
    got = fread(buffer, 1, sizeof buffer - 1, out);
    buffer[got] = '\0';
    TEST_ASSERT_NOT_NULL(strstr(buffer, "breakpoint at line 3"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, ":3 in add"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "$2 = 42"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "42\n"));
    fclose(in);
    fclose(out);
    fclose(err);
    remove(path);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_format_indentation_and_spacing);
    RUN_TEST(test_format_comments_and_blank_lines);
    RUN_TEST(test_format_generics_and_comparisons);
    RUN_TEST(test_format_literals_unchanged);
    RUN_TEST(test_format_preserves_behavior);
    RUN_TEST(test_repl_persistent_bindings_and_multiline);
    RUN_TEST(test_repl_errors_do_not_commit);
    RUN_TEST(test_debug_breakpoint_step_locals);
    return UNITY_END();
}
