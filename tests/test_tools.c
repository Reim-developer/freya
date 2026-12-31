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
        "PRIVATE FUNCTION main( )RETURNS IMMUTABLE VALUE void:\n"
        "MUTABLE VALUE VARIABLE total:integer=0\n"
        "FOR IMMUTABLE VALUE i:integer IN 0..10:\n"
        "IF i%2 EQUAL 0:\n"
        "BIND total + i TO total\n"
        "ELSE:\n"
        "BIND total - 1 TO total\n"
        "END\n"
        "END\n"
        "print(total)\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..10:\n"
        "\t\tIF i % 2 EQUAL 0:\n"
        "\t\t\tBIND total + i TO total\n"
        "\t\tELSE:\n"
        "\t\t\tBIND total - 1 TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
}

static void test_format_host_declaration(void) {
    expect_format(
        "PUBLIC NATIVE FUNCTION native_add( IMMUTABLE VALUE x:integer,IMMUTABLE VALUE y:integer ) RETURNS IMMUTABLE VALUE integer\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(native_add(20,22))\n"
        "END FUNCTION main\n",
        "PUBLIC NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer,\n"
        "\tIMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(native_add(20, 22))\n"
        "END FUNCTION main\n");
}

static void test_format_comments_and_blank_lines(void) {
    expect_format(
        "/* header */\n"
        "\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void: /* entry */\n"
        "        /* body comment */\n"
        "        print(1)   /* trailing */\n"
        "END FUNCTION main\n"
        "/* footer */\n",
        "/* header */\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:  /* entry */\n"
        "\t/* body comment */\n"
        "\tprint(1)  /* trailing */\n"
        "END FUNCTION main\n"
        "\n"
        "/* footer */\n");
    expect_format(
        "/* header /* nested */ still */\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1) /* trailing */\n"
        "\t/* standalone\n"
        "\t   spanning lines */\n"
        "\tprint(2)\n"
        "END FUNCTION main\n",
        "/* header /* nested */ still */\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)  /* trailing */\n"
        "\t/* standalone\n"
        "\t   spanning lines */\n"
        "\tprint(2)\n"
        "END FUNCTION main\n");
}

static void test_format_generics_and_comparisons(void) {
    expect_format(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE values: Map OF string TO integer = NEW Map OF string TO integer()\n"
        "\tMUTABLE VALUE VARIABLE nested: Iterator OF (Iterator OF integer) = repeat OF integer(1).map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\tIF len(values) GREATER THAN 0 AND 1 LESS THAN 2:\n"
        "\t\tprint(values)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE values: Map OF string TO integer = NEW Map OF string TO integer()\n"
        "\tMUTABLE VALUE VARIABLE nested: Iterator OF (Iterator OF integer) = repeat OF integer(1)\n"
        "\t\t.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\n"
        "\tIF len(values) GREATER THAN 0 AND 1 LESS THAN 2:\n"
        "\t\tprint(values)\n"
        "\tEND\n"
        "END FUNCTION main\n");
}

static void test_format_literals_unchanged(void) {
    expect_format(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"a {1 + 2} b\")\n"
        "\tprint(31)\n"
        "\tprint(- 3)\n"
        "\tprint(NOT TRUE)\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"a {1 + 2} b\")\n"
        "\tprint(31)\n"
        "\tprint(-3)\n"
        "\tprint(NOT TRUE)\n"
        "END FUNCTION main\n");
}

/* Formatting a program must not change what it does. */
static void test_format_preserves_behavior(void) {
    const char *source =
        "PRIVATE STRUCTURE Point:\n"
        "PUBLIC MUTABLE VALUE FIELD x:integer\n"
        "PUBLIC MUTABLE VALUE FIELD y:integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main()RETURNS IMMUTABLE VALUE void:\n"
        "MUTABLE VALUE VARIABLE p:Point=NEW Point(x:1,y:2)\n"
        "print(MATCH p { CASE Point { x: 1, y: IMMUTABLE VALUE y } THEN y, CASE Point { x: IMMUTABLE VALUE x, .. } THEN x })\n"
        "END FUNCTION main\n";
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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = first_value + second_value +\n"
        "\t\tthird_value\n"
        "\tprint(values\n"
        "\t\t.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x * x)\n"
        "\t\t.filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0)\n"
        "\t\t.sum())\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1,\n"
        "\t\t2, 3 END\n"
        "\tprint(total + xs AT 0)\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = first_value + second_value + third_value\n"
        "\n"
        "\tprint(values\n"
        "\t\t.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x *\n"
        "\t\tx)\n"
        "\t\t.filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x %\n"
        "\t\t2 EQUAL 0).sum())\n"
        "\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\n"
        "\tprint(total + xs AT 0)\n"
        "END FUNCTION main\n");
}

/* A line past the width wraps after a binary operator, filling
   the first line before breaking. */
static void test_format_reflow_wraps_long_binary(void) {
    expect_format(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE combined: integer = alpha_value + beta_value + gamma_value + delta_value + epsilon_value + zeta_value + eta_value\n"
        "\tprint(combined)\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE combined: integer = alpha_value + beta_value + gamma_value +\n"
        "\t\tdelta_value + epsilon_value + zeta_value + eta_value\n"
        "\n"
        "\tprint(combined)\n"
        "END FUNCTION main\n");
}

/* Call arguments wrap after a comma inside the brackets, and a
   method chain wraps before a method dot. */
static void test_format_reflow_wraps_call_args_and_chain(void) {
    expect_format(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(compute_something(first_argument, second_argument, third_argument, fourth_argument, fifth_argument))\n"
        "\tprint(source_values.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x * x).filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0).fold(0, ANONYMOUS FUNCTION (IMMUTABLE VALUE acc: integer, IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN acc + x))\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(compute_something(first_argument, second_argument, third_argument, fourth_argument,\n"
        "\t\tfifth_argument))\n"
        "\tprint(source_values\n"
        "\t\t.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x *\n"
        "\t\tx)\n"
        "\t\t.filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x %\n"
        "\t\t2 EQUAL 0)\n"
        "\t\t.fold(0,\n"
        "\t\tANONYMOUS FUNCTION (IMMUTABLE VALUE acc: integer,\n"
        "\t\tIMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN acc + x))\n"
        "END FUNCTION main\n");
}

/* A comment inside a statement forces a break and stays attached
   to the segment it followed; nothing joins across it. */
static void test_format_reflow_comments_force_breaks(void) {
    expect_format(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 1 + /* add two */\n"
        "\t\t2\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY\n"
        "\t\t/* items */\n"
        "\t\t1, 2 END\n"
        "\tprint(total + xs AT 0)\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 1 +  /* add two */\n"
        "\t\t2\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY\n"
        "\t\t/* items */\n"
        "\t\t1, 2 END\n"
        "\n"
        "\tprint(total + xs AT 0)\n"
        "END FUNCTION main\n");
}

/* Strings, interpolations, and generic argument lists never
   split: an unbreakable line stays long, and a generic type
   wraps after the assignment instead of inside its angles. */
static void test_format_reflow_never_splits_string_or_generic(void) {
    expect_format(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")\n"
        "\tprint(\"value {first_value + second_value + third_value + fourth_value + fifth_value + sixth_value} end\")\n"
        "\tMUTABLE VALUE VARIABLE table: Map OF string TO (Map OF string TO (Map OF string TO (Map OF string TO (Map OF string TO (Map OF string TO integer))))) = NEW Map OF string TO integer()\n"
        "\tprint(len(table))\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")\n"
        "\tprint(\"value {first_value + second_value + third_value + fourth_value + fifth_value + sixth_value} end\")\n"
        "\n"
        "\tMUTABLE VALUE VARIABLE table: Map OF string TO (Map OF string TO (Map OF string TO (Map OF string TO (Map OF string TO (Map OF string TO integer))))) =\n"
        "\t\tNEW Map OF string TO integer()\n"
        "\n"
        "\tprint(len(table))\n"
        "END FUNCTION main\n");
}

/* A match arm header wraps at the guard's operators, never after
   the arm colon; the body stays on its own lines. */
static void test_format_reflow_match_colon(void) {
    expect_format(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH Some(3):\n"
        "\t\tCASE Some(IMMUTABLE VALUE value) IF value GREATER THAN 1 AND value LESS THAN 10 AND value NOT EQUAL 5 AND value NOT EQUAL 6 AND value NOT EQUAL 7 AND value NOT EQUAL 8:\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH Some(3):\n"
        "\t\tCASE Some(IMMUTABLE VALUE value) IF value GREATER THAN 1 AND value LESS THAN 10 AND\n"
        "\t\t\tvalue NOT EQUAL 5 AND value NOT EQUAL 6 AND value NOT EQUAL 7 AND value NOT EQUAL 8:\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");
}

/* Reflow is idempotent on a messy mix of split and long lines:
   formatting the formatted output returns it unchanged. Every
   expect_format case above checks this too. */
static void test_format_reflow_idempotent(void) {
    const char *source =
        "PRIVATE FUNCTION main( )RETURNS IMMUTABLE VALUE void:\n"
        "MUTABLE VALUE VARIABLE total:integer=alpha_value+beta_value+\n"
        "gamma_value DIV partial\n"
        "print(source_values\n"
        ".map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x * x)\n"
        ".filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0).sum())\n"
        "MUTABLE VALUE VARIABLE combined: integer = alpha_value + beta_value + gamma_value + delta_value + epsilon_value + zeta_value + eta_value\n"
        "print(combined)\n"
        "END FUNCTION main\n";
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
        "PRIVATE FUNCTION compute(IMMUTABLE VALUE first: integer, IMMUTABLE VALUE second: integer, IMMUTABLE VALUE third: integer, IMMUTABLE VALUE fourth: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN first + second + third + fourth\n"
        "END FUNCTION compute\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 1, 2, 3, 4, 5, 6 END\n"
        "\tMUTABLE VALUE VARIABLE first_argument_value: integer = 1000\n"
        "\tMUTABLE VALUE VARIABLE second_argument_value: integer = 2000\n"
        "\tMUTABLE VALUE VARIABLE third_argument_value: integer = 3000\n"
        "\tMUTABLE VALUE VARIABLE fourth_argument_value: integer = 4000\n"
        "\tMUTABLE VALUE VARIABLE total: integer = compute(first_argument_value, second_argument_value, third_argument_value, fourth_argument_value)\n"
        "\tprint(total + values.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x * x).filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0).sum())\n"
        "END FUNCTION main\n";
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
    expect_repl("IMMUTABLE VALUE VARIABLE x: integer = 40\n"
    	"x + 2\n"
    	"PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN n * 2\n"
    	"END FUNCTION double\n"
    	"double(x)\n"
    	"MUTABLE VALUE VARIABLE total: integer = 0\n"
    	"FOR IMMUTABLE VALUE i: integer IN 0..5:\n"
    	"\tBIND total + i TO total\n"
    	"END\n"
    	"total\n",
                "42\n80\n10\n", NULL);
}

static void test_repl_host_declaration(void) {
    expect_repl("PRIVATE NATIVE FUNCTION native_add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer\n"
    	"print(native_add(20, 22))\n"
    	"print(42)\n",
                "42\n", "native function 'native_add' is not registered");
}

static void test_repl_errors_do_not_commit(void) {
    expect_repl("IMMUTABLE VALUE VARIABLE x: integer = \"no\"\n"
    	"1 / 0\n"
    	"2 + 3\n",
                "5\n", "error");
}

/* Appends one x to a file and prints the new length, so a
   replayed input is visible in both the file and the output. */
static const char *repl_append_x_decl =
    "FROM std IMPORT fs\n"
    "PRIVATE FUNCTION append_x(IMMUTABLE VALUE path: string) RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE old: string = fs::read(path).value_or(EMPTY STRING)\n"
    "\tIMMUTABLE VALUE VARIABLE written: Result OF integer AND string = fs::write(path, old + \"x\")\n"
    "\tMATCH written:\n"
    "\t\tCASE Success(IMMUTABLE VALUE count):\n"
    "\t\t\tprint(count)\n"
    "\t\tEND\n"
    "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
    "\t\t\tprint(message)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION append_x\n";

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
    expect_repl("FROM std IMPORT io\n"
    	"IMMUTABLE VALUE VARIABLE s: Maybe OF string = io::read_line()\n"
    	"hello from stdin\n"
    	"MATCH s:\n"
    	"\tCASE Some(IMMUTABLE VALUE value):\n"
    	"\t\tprint(value)\n"
    	"\tEND\n"
    	"\tCASE None:\n"
    	"\t\tprint(\"none\")\n"
    	"\tEND\n"
    	"END\n"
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
    strcat(input, "MUTABLE VALUE VARIABLE x: integer = 1\n"
    	"IF TRUE:\n"
    	"\tappend_x(\"test_repl_error_once.txt\")\n"
    	"\tBIND 99 TO x\n"
    	"\tIMMUTABLE VALUE VARIABLE y: integer = 1 / 0\n"
    	"END\n"
    	"x\n"
    	"IMMUTABLE VALUE VARIABLE y: integer = 1 / 0\n"
    	"IMMUTABLE VALUE VARIABLE y: integer = 7\n"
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
    expect_repl("MUTABLE VALUE VARIABLE x: integer = 1\n"
    	"IMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE x () RETURNS IMMUTABLE VALUE integer THEN x\n"
    	"BIND 2 TO x\n"
    	"f()\n"
    	"IMMUTABLE VALUE VARIABLE g: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE x () RETURNS IMMUTABLE VALUE integer:\n"
    	"\tBIND x + 10 TO x\n"
    	"\tRETURN x\n"
    	"END\n"
    	"g()\n"
    	"x\n",
                "2\n12\n12\n", NULL);
}

static void test_repl_lambda_identity_across_declaration(void) {
    /* The declaration's lambda renumbers the session lambda in
       the fresh compilation; each must keep its own body. */
    expect_repl("MUTABLE VALUE VARIABLE x: integer = 5\n"
    	"IMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE x () RETURNS IMMUTABLE VALUE integer THEN x\n"
    	"PRIVATE FUNCTION g() RETURNS IMMUTABLE VALUE integer:\n"
    	"\tIMMUTABLE VALUE VARIABLE h: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE integer THEN 100\n"
    	"\tRETURN h()\n"
    	"END FUNCTION g\n"
    	"g()\n"
    	"f()\n"
    	"BIND 6 TO x\n"
    	"f()\n",
                "100\n5\n6\n", NULL);
}

static void test_repl_generic_instantiated_later(void) {
    expect_repl("FROM std IMPORT typing\n"
    	"PRIVATE GENERIC FUNCTION id(IMMUTABLE VALUE v: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
    	"\tRETURN v\n"
    	"END FUNCTION id\n"
    	"id OF integer(41) + 1\n"
    	"id OF string(\"hi\")\n",
                "42\nhi\n", NULL);
}

static void test_repl_redeclaration_is_error(void) {
    expect_repl("IMMUTABLE VALUE VARIABLE x: integer = 40\n"
    	"IMMUTABLE VALUE VARIABLE x: integer = 1\n"
    	"x + 2\n"
    	"PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN n * 2\n"
    	"END FUNCTION double\n"
    	"PRIVATE FUNCTION double(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN n + n\n"
    	"END FUNCTION double\n"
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
    run_debug("PRIVATE FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tMUTABLE VALUE VARIABLE sum: integer = a + b\n"
    	"\tRETURN sum\n"
    	"END FUNCTION add\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE total: integer = add(20, 22)\n"
    	"\tprint(total)\n"
    	"END FUNCTION main\n",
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
    run_debug("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE x: integer = 1\n"
    	"\tIF x EQUAL 1:\n"
    	"\t\tMUTABLE VALUE SHADOW VARIABLE x: integer = 2\n"
    	"\t\tprint(x)\n"
    	"\tEND\n"
    	"\tprint(x)\n"
    	"END FUNCTION main\n",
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
    run_debug("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    	"\tIF total EQUAL 0:\n"
    	"\t\tMUTABLE VALUE VARIABLE inner: integer = 5\n"
    	"\t\tBIND inner TO total\n"
    	"\tEND\n"
    	"\tprint(total)\n"
    	"END FUNCTION main\n",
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
    run_debug("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    	"\tFOR IMMUTABLE VALUE i: integer IN ARRAY 10, 20, 30 END:\n"
    	"\t\tBIND total + i TO total\n"
    	"\tEND\n"
    	"\tprint(total)\n"
    	"END FUNCTION main\n",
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
    run_debug("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    	"\tFOR IMMUTABLE VALUE i: integer IN ARRAY 10, 20, 30 END:\n"
    	"\t\tBIND total + i TO total\n"
    	"\tEND\n"
    	"\tprint(total)\n"
    	"END FUNCTION main\n",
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
    run_debug("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE base: integer = 40\n"
    	"\tIMMUTABLE VALUE VARIABLE add_base: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE base (IMMUTABLE VALUE step: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\t\tRETURN base + step\n"
    	"\tEND\n"
    	"\tprint(add_base(2))\n"
    	"END FUNCTION main\n",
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
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"IMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
		"IMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
		"SELECT:\n"
		"CASE IMMUTABLE VALUE value =ch.recv():\n"
		"RETURN value.value_or(-1)\n"
		"END\n"
		"DEFAULT:\n"
		"RETURN 0\n"
		"END\n"
		"END\n"
		"END)\n"
		"print(handle.join().value_or(-1))\n"
		"END FUNCTION main\n",
		"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
		"\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
		"\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF integer =\n"
		"\t\tthread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
		"\t\tSELECT:\n"
		"\t\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
		"\t\t\t\tRETURN value.value_or(-1)\n"
		"\t\t\tEND\n"
		"\n"
		"\t\t\tDEFAULT:\n"
		"\t\t\t\tRETURN 0\n"
		"\t\t\tEND\n"
		"\t\tEND\n"
		"\tEND)\n"
		"\n"
		"\tprint(handle.join().value_or(-1))\n"
		"END FUNCTION main\n");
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
        "PRIVATE FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = add(20, 22)\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = \"nope\"\n"
        "END FUNCTION main\n",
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
    expect_format("/* only a comment */\n", "/* only a comment */\n");
    expect_format("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\r\n"
    	"\tprint(1)\r\n"
    	"END FUNCTION main\r\n",
                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                  "\tprint(1)\n"
                  "END FUNCTION main\n");
    expect_format(
        "PRIVATE ENUMERATION Shape:\n"
        "Circle(float)\n"
        "Point\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "IMMUTABLE VALUE VARIABLE s: Shape = Circle(2.0)\n"
        "MATCH s:\n"
        "CASE Circle(IMMUTABLE VALUE r):\n"
        "print(r)\n"
        "END\n"
        "CASE Point:\n"
        "print(0)\n"
        "END\n"
        "END\n"
        "END FUNCTION main\n",
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tPoint\n"
        "END ENUMERATION Shape\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: Shape = Circle(2.0)\n"
        "\n"
        "\tMATCH s:\n"
        "\t\tCASE Circle(IMMUTABLE VALUE r):\n"
        "\t\t\tprint(r)\n"
        "\t\tEND\n"
        "\n"
        "\t\tCASE Point:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");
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
                "/* a comment */\n"
                "1 + 2\n"
                "\"text\"\n"
                "TRUE\n"
                "1.5\n"
                "len(ARRAY 1, 2, 3 END)\n"
                "Some(4).value_or(0)\n",
                "3\ntext\ntrue\n1.5\n3\n4\n",
                NULL);
    /* An unterminated block at EOF is an error, and the
       session still ends cleanly. */
    {
        char out[4096];
        char err[4096];
        run_repl_capture("IF TRUE:\n"
        	"\tprint(1)\n", out,
                         sizeof out, err, sizeof err);
        TEST_ASSERT_NOT_NULL(strstr(err, "error"));
    }
    /* A runtime error in a bare expression does not end
       the session or poison later inputs. */
    expect_repl("IMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
    	"xs AT 9\n"
    	"xs AT 0 + 41\n",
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
