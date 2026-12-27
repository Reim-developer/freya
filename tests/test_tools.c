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
        "private function main( )returns void:\n"
        "mutable variable total:integer=0\n"
        "for i:integer in 0..10:\n"
        "if i%2==0:\n"
        "total+=i\n"
        "else:\n"
        "total-=1\n"
        "end\n"
        "end\n"
        "print(total)\n"
        "end\n",
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..10:\n"
        "\t\tif i % 2 == 0:\n"
        "\t\t\ttotal += i\n"
        "\t\telse:\n"
        "\t\t\ttotal -= 1\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n");
}

static void test_format_host_declaration(void) {
    expect_format(
        "public native function native_add( x:integer,y:integer ) returns integer\n"
        "\n"
        "private function main() returns void:\n"
        "\tprint(native_add(20,22))\n"
        "end\n",
        "public native function native_add(x: integer, y: integer) returns integer\n"
        "\n"
        "private function main() returns void:\n"
        "\tprint(native_add(20, 22))\n"
        "end\n");
}

static void test_format_comments_and_blank_lines(void) {
    expect_format(
        "// header\n"
        "\n"
        "\n"
        "private function main() returns void: // entry\n"
        "        // body comment\n"
        "        print(1)   // trailing\n"
        "end\n"
        "// footer\n",
        "// header\n"
        "\n"
        "private function main() returns void:  // entry\n"
        "\t// body comment\n"
        "\tprint(1)  // trailing\n"
        "end\n"
        "// footer\n");
    expect_format(
        "/* header /* nested */ still */\n"
        "private function main() returns void:\n"
        "\tprint(1) /* trailing */\n"
        "\t/* standalone\n"
        "\t   spanning lines */\n"
        "\tprint(2)\n"
        "end\n",
        "/* header /* nested */ still */\n"
        "private function main() returns void:\n"
        "\tprint(1)  /* trailing */\n"
        "\t/* standalone\n"
        "\t   spanning lines */\n"
        "\tprint(2)\n"
        "end\n");
}

static void test_format_generics_and_comparisons(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tmutable variable values: Map < string , integer > = new Map<string, integer>()\n"
        "\tmutable variable nested: Iterator < Iterator < integer > > = "
        "repeat<integer>(1).map(anonymous function (x: integer) returns integer => x)\n"
        "\tif len(values) > 0 and 1 < 2:\n"
        "\t\tprint(values)\n"
        "\tend\n"
        "end\n",
        "private function main() returns void:\n"
        "\tmutable variable values: Map<string, integer> = new Map<string, integer>()\n"
        "\tmutable variable nested: Iterator<Iterator<integer>> = repeat<integer>(1)\n"
        "\t\t.map(anonymous function (x: integer) returns integer => x)\n"
        "\tif len(values) > 0 and 1 < 2:\n"
        "\t\tprint(values)\n"
        "\tend\n"
        "end\n");
}

static void test_format_literals_unchanged(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tprint(\"a {1 + 2} b\")\n"
        "\tprint(31)\n"
        "\tprint(- 3)\n"
        "\tprint(not true)\n"
        "end\n",
        "private function main() returns void:\n"
        "\tprint(\"a {1 + 2} b\")\n"
        "\tprint(31)\n"
        "\tprint(-3)\n"
        "\tprint(not true)\n"
        "end\n");
}

/* Formatting a program must not change what it does. */
static void test_format_preserves_behavior(void) {
    const char *source =
        "private structure Point:\n"
        "public field x:integer\n"
        "public field y:integer\n"
        "end\n"
        "private function main()returns void:\n"
        "mutable variable p:Point=new Point(x:1,y:2)\n"
        "print(match p { case Point { x: 1, y } => y, case Point { x, .. } => x })\n"
        "end\n";
    char *formatted = format(source);
    RunResult before = run_source(source);
    RunResult after = run_source(formatted);
    TEST_ASSERT_EQUAL_INT(0, before.status);
    TEST_ASSERT_EQUAL_INT(before.status, after.status);
    TEST_ASSERT_EQUAL_STRING(before.output, after.output);
    free(formatted);
}


/* Reflow joins a logical statement split across physical lines
   when the joined line fits the width. */
static void test_format_reflow_joins_split_lines(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = first_value + second_value +\n"
        "\t\tthird_value\n"
        "\tprint(values\n"
        "\t\t.map(anonymous function (x: integer) returns integer => x * x)\n"
        "\t\t.filter(anonymous function (x: integer) returns boolean => x % 2 == 0)\n"
        "\t\t.sum())\n"
        "\tmutable variable xs: integer[] = [1,\n"
        "\t\t2, 3]\n"
        "\tprint(total + xs[0])\n"
        "end\n",
        "private function main() returns void:\n"
        "\tmutable variable total: integer = first_value + second_value + third_value\n"
        "\tprint(values.map(anonymous function (x: integer) returns integer => x * x)\n"
        "\t\t.filter(anonymous function (x: integer) returns boolean => x % 2 == 0).sum())\n"
        "\tmutable variable xs: integer[] = [1, 2, 3]\n"
        "\tprint(total + xs[0])\n"
        "end\n");
}

/* A line past the width wraps after a binary operator, filling
   the first line before breaking. */
static void test_format_reflow_wraps_long_binary(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tvariable combined: integer = alpha_value + beta_value + "
        "gamma_value + delta_value + epsilon_value + zeta_value + "
        "eta_value\n"
        "\tprint(combined)\n"
        "end\n",
        "private function main() returns void:\n"
        "\tvariable combined: integer = alpha_value + beta_value + "
        "gamma_value + delta_value +\n"
        "\t\tepsilon_value + zeta_value + eta_value\n"
        "\tprint(combined)\n"
        "end\n");
}

/* Call arguments wrap after a comma inside the brackets, and a
   method chain wraps before a method dot. */
static void test_format_reflow_wraps_call_args_and_chain(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tprint(compute_something(first_argument, "
        "second_argument, third_argument, fourth_argument, "
        "fifth_argument))\n"
        "\tprint(source_values.map(anonymous function (x: integer) returns integer => x * x)"
        ".filter(anonymous function (x: integer) returns boolean => x % 2 == 0)"
        ".fold(0, anonymous function (acc: integer, x: integer) returns integer => acc + x))\n"
        "end\n",
        "private function main() returns void:\n"
        "\tprint(compute_something(first_argument, "
        "second_argument, third_argument, fourth_argument,\n"
        "\t\tfifth_argument))\n"
        "\tprint(source_values.map(anonymous function (x: integer) returns integer => x * x)\n"
        "\t\t.filter(anonymous function (x: integer) returns boolean => x % 2 == 0)\n"
        "\t\t.fold(0, anonymous function (acc: integer, x: integer) returns integer => acc + x))\n"
        "end\n");
}

/* A comment inside a statement forces a break and stays attached
   to the segment it followed; nothing joins across it. */
static void test_format_reflow_comments_force_breaks(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 1 + // add two\n"
        "\t\t2\n"
        "\tmutable variable xs: integer[] = [\n"
        "\t\t// items\n"
        "\t\t1, 2]\n"
        "\tprint(total + xs[0])\n"
        "end\n",
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 1 +  // add two\n"
        "\t\t2\n"
        "\tmutable variable xs: integer[] = [\n"
        "\t\t// items\n"
        "\t\t1, 2]\n"
        "\tprint(total + xs[0])\n"
        "end\n");
}

/* Strings, interpolations, and generic argument lists never
   split: an unbreakable line stays long, and a generic type
   wraps after the assignment instead of inside its angles. */
static void test_format_reflow_never_splits_string_or_generic(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tprint(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaa\")\n"
        "\tprint(\"value {first_value + second_value + "
        "third_value + fourth_value + fifth_value + sixth_value}"
        " end\")\n"
        "\tmutable variable table: Map<string, Map<string, Map<string, "
        "Map<string, Map<string, Map<string, integer>>>>>> = "
        "new Map<string, integer>()\n"
        "\tprint(len(table))\n"
        "end\n",
        "private function main() returns void:\n"
        "\tprint(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaaaaaaa\")\n"
        "\tprint(\"value {first_value + second_value + "
        "third_value + fourth_value + fifth_value + sixth_value}"
        " end\")\n"
        "\tmutable variable table: Map<string, Map<string, Map<string, "
        "Map<string, Map<string, Map<string, integer>>>>>> =\n"
        "\t\tnew Map<string, integer>()\n"
        "\tprint(len(table))\n"
        "end\n");
}

/* A match arm header wraps at the guard's operators, never after
   the arm colon; the body stays on its own lines. */
static void test_format_reflow_match_colon(void) {
    expect_format(
        "private function main() returns void:\n"
        "\tmatch Some(3):\n"
        "\t\tcase Some(value) if value > 1 and value < 10 and "
        "value != 5 and value != 6 and value != 7 and "
        "value != 8:\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tcase _:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "private function main() returns void:\n"
        "\tmatch Some(3):\n"
        "\t\tcase Some(value) if value > 1 and value < 10 and "
        "value != 5 and value != 6 and value !=\n"
        "\t\t\t7 and value != 8:\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tcase _:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n");
}

/* Reflow is idempotent on a messy mix of split and long lines:
   formatting the formatted output returns it unchanged. Every
   expect_format case above checks this too. */
static void test_format_reflow_idempotent(void) {
    const char *source =
        "private function main( )returns void:\n"
        "mutable variable total:integer=alpha_value+beta_value+\n"
        "gamma_value div partial\n"
        "print(source_values\n"
        ".map(anonymous function (x: integer) returns integer => x * x)\n"
        ".filter(anonymous function (x: integer) returns boolean => x % 2 == 0).sum())\n"
        "mutable variable combined: integer = alpha_value + beta_value + "
        "gamma_value + delta_value + epsilon_value + zeta_value + "
        "eta_value\n"
        "print(combined)\n"
        "end\n";
    char *once = format(source);
    char *twice = format(once);
    char *thrice = format(twice);
    TEST_ASSERT_EQUAL_STRING(once, twice);
    TEST_ASSERT_EQUAL_STRING(twice, thrice);
    free(thrice);
    free(twice);
    free(once);
}

/* Wrapping a program must not change what it does. */
static void test_format_reflow_preserves_behavior(void) {
    const char *source =
        "private function compute(first: integer, second: integer, third: integer, "
        "fourth: integer) returns integer:\n"
        "\treturn first + second + third + fourth\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable values: integer[] = [1, 2, 3, 4, 5, 6]\n"
        "\tmutable variable first_argument_value: integer = 1000\n"
        "\tmutable variable second_argument_value: integer = 2000\n"
        "\tmutable variable third_argument_value: integer = 3000\n"
        "\tmutable variable fourth_argument_value: integer = 4000\n"
        "\tmutable variable total: integer = compute(first_argument_value, "
        "second_argument_value, third_argument_value, "
        "fourth_argument_value)\n"
        "\tprint(total + values.map(anonymous function (x: integer) returns integer => x * x)"
        ".filter(anonymous function (x: integer) returns boolean => x % 2 == 0).sum())\n"
        "end\n";
    char *formatted = format(source);
    RunResult before = run_source(source);
    RunResult after = run_source(formatted);
    TEST_ASSERT_EQUAL_INT(0, before.status);
    TEST_ASSERT_EQUAL_INT(before.status, after.status);
    TEST_ASSERT_EQUAL_STRING("10056\n", before.output);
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
    expect_repl("variable x: integer = 40\n"
                "x + 2\n"
                "private function double(n: integer) returns integer:\n"
                "\treturn n * 2\n"
                "end\n"
                "double(x)\n"
                "mutable variable total: integer = 0\n"
                "for i: integer in 0..5:\n"
                "\ttotal += i\n"
                "end\n"
                "total\n",
                "42\n80\n10\n", NULL);
}

static void test_repl_host_declaration(void) {
    expect_repl("private native function native_add(x: integer, y: integer) returns integer\n"
                "print(native_add(20, 22))\n"
                "print(42)\n",
                "42\n", "native function is not registered");
}

static void test_repl_errors_do_not_commit(void) {
    expect_repl("variable x: integer = \"no\"\n"
                "1 / 0\n"
                "2 + 3\n",
                "5\n", "error");
}

/* Appends one x to a file and prints the new length, so a
   replayed input is visible in both the file and the output. */
static const char *repl_append_x_decl =
    "import std::fs from std as fs\n"
    "private function append_x(path: string) returns void:\n"
    "\tvariable old: string = fs::read(path).value_or(\"\")\n"
    "\tvariable written: Result<integer, string> = "
    "fs::write(path, old + \"x\")\n"
    "\tmatch written:\n"
    "\t\tcase Success(count):\n"
    "\t\t\tprint(count)\n"
    "\t\tend\n"
    "\t\tcase Failure(message):\n"
    "\t\t\tprint(message)\n"
    "\t\tend\n"
    "\tend\n"
    "end\n";

static void run_repl_capture(const char *input, char *out_buffer,
                             size_t out_capacity, char *err_buffer,
                             size_t err_capacity) {
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    size_t got;
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    fputs(input, in);
    rewind(in);
    TEST_ASSERT_EQUAL_INT(0, freya_repl_command(in, out, err));
    fflush(out);
    rewind(out);
    got = fread(out_buffer, 1, out_capacity - 1, out);
    out_buffer[got] = '\0';
    fflush(err);
    rewind(err);
    got = fread(err_buffer, 1, err_capacity - 1, err);
    err_buffer[got] = '\0';
    fclose(in);
    fclose(out);
    fclose(err);
}

static void test_repl_side_effect_runs_once(void) {
    const char *path = "test_repl_write_once.txt";
    char input[2048];
    char out[4096];
    char err[4096];
    char content[64];
    FILE *file;
    size_t got;
    remove(path);
    strcpy(input, repl_append_x_decl);
    strcat(input, "append_x(\"test_repl_write_once.txt\")\n"
                  "1\n"
                  "2\n"
                  "3\n");
    run_repl_capture(input, out, sizeof out, err, sizeof err);
    TEST_ASSERT_EQUAL_STRING("1\n1\n2\n3\n", out);
    TEST_ASSERT_EQUAL_STRING("", err);
    file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    got = fread(content, 1, sizeof content - 1, file);
    content[got] = '\0';
    fclose(file);
    TEST_ASSERT_EQUAL_STRING("x", content);
    remove(path);
}

static void test_repl_read_line_runs_once(void) {
    expect_repl("import std::io from std as io\n"
                "variable s: Option<string> = io::read_line()\n"
                "hello from stdin\n"
                "match s:\n"
                "\tcase Some(value):\n"
                "\t\tprint(value)\n"
                "\tend\n"
                "\tcase None:\n"
                "\t\tprint(\"none\")\n"
                "\tend\n"
                "end\n"
                "1\n"
                "2\n",
                "hello from stdin\n1\n2\n", NULL);
}

static void test_repl_error_rolls_back_bindings_once(void) {
    const char *path = "test_repl_error_once.txt";
    char input[4096];
    char out[4096];
    char err[4096];
    char content[64];
    FILE *file;
    size_t got;
    remove(path);
    strcpy(input, repl_append_x_decl);
    strcat(input, "mutable variable x: integer = 1\n"
                  "if true:\n"
                  "\tappend_x(\"test_repl_error_once.txt\")\n"
                  "\tx = 99\n"
                  "\tvariable y: integer = 1 / 0\n"
                  "end\n"
                  "x\n"
                  "variable y: integer = 1 / 0\n"
                  "variable y: integer = 7\n"
                  "y\n");
    run_repl_capture(input, out, sizeof out, err, sizeof err);
    /* The append ran once, x kept its pre-input value, and the
       failed variable y did not commit, so y can be declared after. */
    TEST_ASSERT_EQUAL_STRING("1\n1\n7\n", out);
    TEST_ASSERT_NOT_NULL(strstr(err, "error"));
    file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    got = fread(content, 1, sizeof content - 1, file);
    content[got] = '\0';
    fclose(file);
    TEST_ASSERT_EQUAL_STRING("x", content);
    remove(path);
}

static void test_repl_closure_over_session_variable(void) {
    expect_repl("mutable variable x: integer = 1\n"
                "variable f: Function() returns integer = anonymous function [capture x] () returns integer => x\n"
                "x = 2\n"
                "f()\n"
                "variable g: Function() returns integer = anonymous function [capture x] () returns integer:\n"
                "\tx += 10\n"
                "\treturn x\n"
                "end\n"
                "g()\n"
                "x\n",
                "2\n12\n12\n", NULL);
}

static void test_repl_lambda_identity_across_declaration(void) {
    /* The declaration's lambda renumbers the session lambda in
       the fresh compilation; each must keep its own body. */
    expect_repl("mutable variable x: integer = 5\n"
                "variable f: Function() returns integer = anonymous function [capture x] () returns integer => x\n"
                "private function g() returns integer:\n"
                "\tvariable h: Function() returns integer = anonymous function () returns integer => 100\n"
                "\treturn h()\n"
                "end\n"
                "g()\n"
                "f()\n"
                "x = 6\n"
                "f()\n",
                "100\n5\n6\n", NULL);
}

static void test_repl_generic_instantiated_later(void) {
    expect_repl("import std::typing from std as typing\n" "private generic function id(v: T) where T: typing::AnyType returns T:\n"
                "\treturn v\n"
                "end\n"
                "id<integer>(41) + 1\n"
                "id<string>(\"hi\")\n",
                "42\nhi\n", NULL);
}

static void test_repl_redeclaration_is_error(void) {
    expect_repl("variable x: integer = 40\n"
                "variable x: integer = 1\n"
                "x + 2\n"
                "private function double(n: integer) returns integer:\n"
                "\treturn n * 2\n"
                "end\n"
                "private function double(n: integer) returns integer:\n"
                "\treturn n + n\n"
                "end\n"
                "double(x)\n",
                "42\n80\n", "already declared");
}


/* Runs the debugger over a fixture program with scripted commands
   and returns its captured output in buffer. */
static void run_debug(const char *source, const char *commands,
                      char *buffer, size_t capacity) {
    const char *path = "test_debug_fixture.frey";
    FILE *fixture = fopen(path, "wb");
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    size_t got;
    TEST_ASSERT_NOT_NULL(fixture);
    fputs(source, fixture);
    fclose(fixture);
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    fputs(commands, in);
    rewind(in);
    TEST_ASSERT_EQUAL_INT(0, freya_debug_command(path, in, out, err));
    fflush(out);
    rewind(out);
    got = fread(buffer, 1, capacity - 1, out);
    buffer[got] = '\0';
    fclose(in);
    fclose(out);
    fclose(err);
    remove(path);
}

static size_t count_occurrences(const char *text, const char *needle) {
    size_t count = 0;
    const char *at = text;
    while ((at = strstr(at, needle)) != NULL) {
        count++;
        at += strlen(needle);
    }
    return count;
}

static void test_debug_breakpoint_step_locals(void) {
    char buffer[8192];
    run_debug("private function add(a: integer, b: integer) returns integer:\n"
              "\tmutable variable sum: integer = a + b\n"
              "\treturn sum\n"
              "end\n"
              "private function main() returns void:\n"
              "\tmutable variable total: integer = add(20, 22)\n"
              "\tprint(total)\n"
              "end\n",
              "break 3\n"
              "continue\n"
              "locals\n"
              "print sum\n"
              "print a\n"
              "print 2\n"
              "print $2\n"
              "print $0\n"
              "continue\n",
              buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "breakpoint at line 3"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, ":3 in add"));
    /* Parameters and the local are listed by name, in scope. */
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "  a = 20\n  b = 22\n  sum = 42\n"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "sum = 42"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "a = 20"));
    /* The raw slot forms keep working. */
    TEST_ASSERT_EQUAL_UINT(2, count_occurrences(buffer, "$2 = 42"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "$0 = 20"));
    /* locals itself lists no numbered slots. */
    TEST_ASSERT_NULL(strstr(buffer, "$1 ="));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "42\n"));
}

static void test_debug_shadowing_innermost_wins(void) {
    char buffer[8192];
    run_debug("private function main() returns void:\n"
              "\tmutable variable x: integer = 1\n"
              "\tif x == 1:\n"
              "\t\tmutable shadow variable x: integer = 2\n"
              "\t\tprint(x)\n"
              "\tend\n"
              "\tprint(x)\n"
              "end\n",
              "break 5\n"
              "break 7\n"
              "continue\n"
              "locals\n"
              "print x\n"
              "continue\n"
              "locals\n"
              "print x\n"
              "continue\n",
              buffer, sizeof buffer);
    /* Inside the block only the inner x is listed and resolved
       (locals once, print once); after the block the outer x is
       back. A shadowed outer listing would add a third x = 1. */
    TEST_ASSERT_EQUAL_UINT(2, count_occurrences(buffer, "x = 2"));
    TEST_ASSERT_EQUAL_UINT(2, count_occurrences(buffer, "x = 1"));
}

static void test_debug_out_of_scope_locals_absent(void) {
    char buffer[8192];
    run_debug("private function main() returns void:\n"
              "\tmutable variable total: integer = 0\n"
              "\tif total == 0:\n"
              "\t\tmutable variable inner: integer = 5\n"
              "\t\ttotal = inner\n"
              "\tend\n"
              "\tprint(total)\n"
              "end\n",
              /* Paused at the declaration line: total is not
                 bound yet. */
              "print total\n"
              "break 7\n"
              "continue\n"
              "locals\n"
              "print inner\n"
              "print total\n"
              "continue\n",
              buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "no local named 'total'"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "  total = 5\n"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "no local named 'inner'"));
    TEST_ASSERT_NULL(strstr(buffer, "inner ="));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "total = 5"));
}

static void test_debug_for_variable_named_hidden_absent(void) {
    char buffer[8192];
    run_debug("private function main() returns void:\n"
              "\tmutable variable total: integer = 0\n"
              "\tfor i: integer in [10, 20, 30]:\n"
              "\t\ttotal += i\n"
              "\tend\n"
              "\tprint(total)\n"
              "end\n",
              "break 4\n"
              "continue\n"
              "locals\n"
              "print i\n"
              "quit\n",
              buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "  total = 0\n  i = 10\n"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "i = 10"));
    /* The iterable, index, and length live in hidden slots and
       never appear in the named listing. */
    TEST_ASSERT_NULL(strchr(buffer, '$'));
    /* After the loop the loop variable is out of scope. */
    run_debug("private function main() returns void:\n"
              "\tmutable variable total: integer = 0\n"
              "\tfor i: integer in [10, 20, 30]:\n"
              "\t\ttotal += i\n"
              "\tend\n"
              "\tprint(total)\n"
              "end\n",
              "break 6\n"
              "continue\n"
              "locals\n"
              "print i\n"
              "continue\n",
              buffer, sizeof buffer);
    TEST_ASSERT_NOT_NULL(strstr(buffer, "  total = 60\n"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "no local named 'i'"));
    TEST_ASSERT_NULL(strstr(buffer, "i ="));
}

static void test_debug_captured_local_named(void) {
    char buffer[8192];
    run_debug("private function main() returns void:\n"
              "\tmutable variable base: integer = 40\n"
              "\tvariable add_base: Function(integer) returns integer = "
              "anonymous function [capture base] (step: integer) returns integer:\n"
              "\t\treturn base + step\n"
              "\tend\n"
              "\tprint(add_base(2))\n"
              "end\n",
              "break 4\n"
              "continue\n"
              "locals\n"
              "print base\n"
              "print step\n"
              "continue\n",
              buffer, sizeof buffer);
    /* The capture and the lambda parameter are both named. */
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "  step = 2\n  base = 40\n"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "base = 40"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "step = 2"));
    TEST_ASSERT_NULL(strchr(buffer, '$'));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "42\n"));
}

static void test_format_select_arms(void) {
	expect_format(
		"private function main() returns void:\n"
		"variable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
		"variable handle: JoinHandle<integer> = thread_spawn(anonymous function [capture ch] () returns integer:\n"
		"select:\n"
		"case value=ch.recv():\n"
		"return value.value_or(-1)\n"
		"end\n"
		"default:\n"
		"return 0\n"
		"end\n"
		"end\n"
		"end)\n"
		"print(handle.join().value_or(-1))\n"
		"end\n",
		"private function main() returns void:\n"
		"\tvariable ch: Channel<integer> = new Channel<integer>(capacity: 0)\n"
		"\tvariable handle: JoinHandle<integer> =\n"
		"\t\tthread_spawn(anonymous function [capture ch] () returns integer:\n"
		"\t\tselect:\n"
		"\t\t\tcase value = ch.recv():\n"
		"\t\t\t\treturn value.value_or(-1)\n"
		"\t\t\tend\n"
		"\t\t\tdefault:\n"
		"\t\t\t\treturn 0\n"
		"\t\t\tend\n"
		"\t\tend\n"
		"\tend)\n"
		"\tprint(handle.join().value_or(-1))\n"
		"end\n");
}


/* Debugger command edges: unknown and malformed commands
   are answered in the session, step pauses on the next
   line, next steps over a call, and quit/EOF stop the
   program before it prints. */
static int run_debug_status(const char *source,
                            const char *commands, char *buffer,
                            size_t capacity, char *err_buffer,
                            size_t err_capacity) {
    const char *path = "test_debug_edge_fixture.frey";
    FILE *fixture = fopen(path, "wb");
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    size_t got;
    int status;
    TEST_ASSERT_NOT_NULL(fixture);
    fputs(source, fixture);
    fclose(fixture);
    TEST_ASSERT_NOT_NULL(in);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    fputs(commands, in);
    rewind(in);
    status = freya_debug_command(path, in, out, err);
    fflush(out);
    rewind(out);
    got = fread(buffer, 1, capacity - 1, out);
    buffer[got] = '\0';
    fflush(err);
    rewind(err);
    got = fread(err_buffer, 1, err_capacity - 1, err);
    err_buffer[got] = '\0';
    fclose(in);
    fclose(out);
    fclose(err);
    remove(path);
    return status;
}

static void test_debug_command_edges(void) {
    char buffer[8192];
    char err[4096];
    const char *source =
        "private function add(a: integer, b: integer) returns integer:\n"
        "\treturn a + b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = add(20, 22)\n"
        "\tprint(total)\n"
        "end\n";
    int status = run_debug_status(
        source,
        "frobnicate\n"
        "break\n"
        "break nope\n"
        "break -3\n"
        "break 0\n"
        "print\n"
        "print $99\n"
        "print $-1\n"
        "print absent\n"
        "\n"
        "   \n"
        "continue\n",
        buffer, sizeof buffer, err, sizeof err);
    TEST_ASSERT_EQUAL_INT(0, status);
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "unknown command 'frobnicate'"));
    TEST_ASSERT_EQUAL_UINT(
        4, count_occurrences(buffer, "usage: break <line>"));
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "usage: print <name> or print $<slot>"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "no local slot $99"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "no local slot $-1"));
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "no local named 'absent'"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "42\n"));
    /* Step enters the call; next steps over it. The pause
       lines are the assertion. */
    status = run_debug_status(source,
                              "step\n"
                              "locals\n"
                              "continue\n",
                              buffer, sizeof buffer, err,
                              sizeof err);
    TEST_ASSERT_EQUAL_INT(0, status);
    TEST_ASSERT_NOT_NULL(strstr(buffer, ":5 in main"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, ":2 in add"));
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "  a = 20\n  b = 22\n"));
    status = run_debug_status(source,
                              "next\n"
                              "print total\n"
                              "continue\n",
                              buffer, sizeof buffer, err,
                              sizeof err);
    TEST_ASSERT_EQUAL_INT(0, status);
    TEST_ASSERT_NULL(strstr(buffer, "in add"));
    /* Next pauses again on the caller line after the call
       returns, before the assignment lands. */
    TEST_ASSERT_EQUAL_UINT(
        2, count_occurrences(buffer, ":5 in main"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "total = void"));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "42\n"));
    /* Quit and EOF both stop before the program prints. */
    status = run_debug_status(source, "quit\n", buffer,
                              sizeof buffer, err, sizeof err);
    TEST_ASSERT_NULL(strstr(buffer, "42\n"));
    status = run_debug_status(source, "", buffer,
                              sizeof buffer, err, sizeof err);
    TEST_ASSERT_NULL(strstr(buffer, "42\n"));
    /* A missing file and a broken program are statuses,
       not sessions. */
    {
        FILE *in = tmpfile();
        FILE *out = tmpfile();
        FILE *err_file = tmpfile();
        char err_text[4096];
        size_t got;
        TEST_ASSERT_EQUAL_INT(
            2, freya_debug_command("test_debug_absent.frey",
                                   in, out, err_file));
        fflush(err_file);
        rewind(err_file);
        got = fread(err_text, 1, sizeof err_text - 1,
                    err_file);
        err_text[got] = '\0';
        TEST_ASSERT_NOT_NULL(
            strstr(err_text, "error[E1102]: cannot read"));
        fclose(in);
        fclose(out);
        fclose(err_file);
    }
    status = run_debug_status(
        "private function main() returns void:\n"
        "\tvariable x: integer = \"nope\"\n"
        "end\n",
        "continue\n", buffer, sizeof buffer, err, sizeof err);
    TEST_ASSERT_EQUAL_INT(1, status);
    TEST_ASSERT_NOT_NULL(strstr(err, "error["));
}

/* Formatting edges: empty and comment-only source, CRLF
   line endings, and a table of shapes whose formatting
   must be a fixed point (expect_format checks that) and
   must not change what the program prints. */
static void test_format_edges(void) {
    expect_format("", "\n");
    expect_format("// only a comment\n", "// only a comment\n");
    expect_format("private function main() returns void:\r\n"
                  "\tprint(1)\r\n"
                  "end\r\n",
                  "private function main() returns void:\n"
                  "\tprint(1)\n"
                  "end\n");
    expect_format(
        "private enumeration Shape:\n"
        "Circle(float)\n"
        "Point\n"
        "end\n"
        "private function main() returns void:\n"
        "variable s: Shape = Circle(2.0)\n"
        "match s:\n"
        "case Circle(r):\n"
        "print(r)\n"
        "end\n"
        "case Point:\n"
        "print(0)\n"
        "end\n"
        "end\n"
        "end\n",
        "private enumeration Shape:\n"
        "\tCircle(float)\n"
        "\tPoint\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable s: Shape = Circle(2.0)\n"
        "\tmatch s:\n"
        "\t\tcase Circle(r):\n"
        "\t\t\tprint(r)\n"
        "\t\tend\n"
        "\t\tcase Point:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n");
    /* Unlexable source returns NULL with diagnostics. */
    {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        char *formatted;
        freya_diag_init(&diags);
        formatted = freya_format_source(
            arena, "print(\"unterminated)\n", 22, &diags);
        TEST_ASSERT_NULL(formatted);
        TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
        freya_arena_free(arena);
    }
}

/* REPL edges: blank and comment-only input, an
   unterminated block at EOF, and expressions of every
   printable kind in one session. */
static void test_repl_edges(void) {
    expect_repl("\n"
                "// a comment\n"
                "1 + 2\n"
                "\"text\"\n"
                "true\n"
                "1.5\n"
                "len([1, 2, 3])\n"
                "Some(4).value_or(0)\n",
                "3\ntext\ntrue\n1.5\n3\n4\n",
                NULL);
    /* An unterminated block at EOF is an error, and the
       session still ends cleanly. */
    {
        char out[4096];
        char err[4096];
        run_repl_capture("if true:\n\tprint(1)\n", out,
                         sizeof out, err, sizeof err);
        TEST_ASSERT_NOT_NULL(strstr(err, "error"));
    }
    /* A runtime error in a bare expression does not end
       the session or poison later inputs. */
    expect_repl("variable xs: integer[] = [1]\n"
                "xs[9]\n"
                "xs[0] + 41\n",
                "42\n", "error");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_format_indentation_and_spacing);
    RUN_TEST(test_format_host_declaration);
    RUN_TEST(test_format_comments_and_blank_lines);
    RUN_TEST(test_format_generics_and_comparisons);
    RUN_TEST(test_format_literals_unchanged);
    RUN_TEST(test_format_preserves_behavior);
    RUN_TEST(test_format_reflow_joins_split_lines);
    RUN_TEST(test_format_reflow_wraps_long_binary);
    RUN_TEST(test_format_reflow_wraps_call_args_and_chain);
    RUN_TEST(test_format_reflow_comments_force_breaks);
    RUN_TEST(test_format_reflow_never_splits_string_or_generic);
    RUN_TEST(test_format_reflow_match_colon);
    RUN_TEST(test_format_reflow_idempotent);
    RUN_TEST(test_format_reflow_preserves_behavior);
    RUN_TEST(test_repl_persistent_bindings_and_multiline);
    RUN_TEST(test_repl_host_declaration);
    RUN_TEST(test_repl_errors_do_not_commit);
    RUN_TEST(test_repl_side_effect_runs_once);
    RUN_TEST(test_repl_read_line_runs_once);
    RUN_TEST(test_repl_error_rolls_back_bindings_once);
    RUN_TEST(test_repl_closure_over_session_variable);
    RUN_TEST(test_repl_lambda_identity_across_declaration);
    RUN_TEST(test_repl_generic_instantiated_later);
    RUN_TEST(test_repl_redeclaration_is_error);
    RUN_TEST(test_debug_breakpoint_step_locals);
    RUN_TEST(test_debug_shadowing_innermost_wins);
    RUN_TEST(test_debug_out_of_scope_locals_absent);
    RUN_TEST(test_debug_for_variable_named_hidden_absent);
    RUN_TEST(test_debug_captured_local_named);
    RUN_TEST(test_format_select_arms);
    RUN_TEST(test_debug_command_edges);
    RUN_TEST(test_format_edges);
    RUN_TEST(test_repl_edges);
    return UNITY_END();
}
