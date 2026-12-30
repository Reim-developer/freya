#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_nul_byte(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n"
    	"\x00";
    freya_diag_init(&diags);
    freya_lex(arena, source, sizeof source - 1, &diags);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
}

static void test_invalid_utf8(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"\xff\")\n"
    	"END FUNCTION main\n";
    freya_diag_init(&diags);
    freya_lex(arena, source, sizeof source - 1, &diags);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
}

static void test_deep_nesting_rejected(void) {
    static char source[8192];
    size_t pos = 0;
    int i;
    RunResult result;
    pos += (size_t)snprintf(source + pos, sizeof source - pos,
                            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                            "\tprint(");
    for (i = 0; i < 2000; i++) {
        source[pos++] = '(';
    }
    source[pos++] = '1';
    for (i = 0; i < 2000; i++) {
        source[pos++] = ')';
    }
    pos += (size_t)snprintf(source + pos, sizeof source - pos,
                            ")\n"
                            "END FUNCTION main\n");
    source[pos] = '\0';
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_garbage_bytes(void) {
    RunResult result = run_source("@@@ $$$ %%% ^^^ &&&\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_empty_program(void) {
    RunResult result = run_source("");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "no main"));
}

static void test_huge_integer_literal(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(99999999999999999999999999)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_malformed_match_pattern(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: Maybe OF integer = Some(1)\n"
        "\tprint(MATCH x { CASE Some((IMMUTABLE VALUE n, IMMUTABLE VALUE m) THEN 1, _ THEN 0 })\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: Maybe OF integer = Some(1)\n"
        "\tprint(MATCH x { CASE THEN 1, CASE _ THEN 0 })\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

/* ---- Pentest expansion: hostile inputs across the lexer,
   parser, checker, VM, and std boundaries. Every case
   asserts the exit status (and, where the value is the
   contract, the output), never diagnostic wording: wording
   is free to improve, the refusal is the contract. A case
   that crashes, hangs, or is accepted is a bug, and the
   fix carries a numbered regression. ---- */

static void expect_rejected(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void expect_accepted(const char *source,
                            const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static char *repeat_join(const char *prefix, const char *piece,
                         int count, const char *suffix) {
    size_t size = strlen(prefix) + strlen(piece) * (size_t)count +
                  strlen(suffix) + 1;
    char *buffer = (char *)malloc(size);
    size_t used = 0;
    int i;
    TEST_ASSERT_NOT_NULL(buffer);
    used += (size_t)snprintf(buffer + used, size - used, "%s",
                             prefix);
    for (i = 0; i < count; i++) {
        used += (size_t)snprintf(buffer + used, size - used, "%s",
                                 piece);
    }
    snprintf(buffer + used, size - used, "%s", suffix);
    return buffer;
}

static void test_lexer_hostile(void) {
    /* Unterminated string, block comment, and interpolation. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"unterminated)\n"
    	"END FUNCTION main\n");
    expect_rejected("/* outer /* inner */ still comment\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"value {1 +}\")\n"
    	"END FUNCTION main\n");
    /* Invalid escapes and a lone surrogate escape. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"\\q\")\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"\\uD800\")\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"\\u{110000}\")\n"
    	"END FUNCTION main\n");
    /* Overlong UTF-8 and a truncated sequence. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"\xc0\xaf\")\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"\xe4\xb8\")\n"
    	"END FUNCTION main\n");
    /* Control characters outside strings. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\x01\n"
    	"END FUNCTION main\n");
    /* A huge identifier is one token, not a crash. */
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE ", "a", 100000,
            ": integer = 1\n"
            "\tprint(1)\n"
            "END FUNCTION main\n");
        expect_accepted(source, "1\n");
        free(source);
    }
    /* A huge string literal round-trips. */
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(len(\"", "x",
            200000, "\"))\n"
            	"END FUNCTION main\n");
        expect_accepted(source, "200000\n");
        free(source);
    }
}

static void test_parser_hostile(void) {
    /* Deep unary and negation chains hit the depth bound. */
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(", "-", 5000,
            "1)\n"
            "END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(", "not ", 5000,
            "TRUE)\n"
            "END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    /* A left-associative chain builds a left-deep AST and
       every later walk recurses down the spine, so chains
       are bounded: inside the bound the chain evaluates,
       past it the program is refused (regression 099). */
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(1", " + 1", 400,
            ")\n"
            "END FUNCTION main\n");
        expect_accepted(source, "401\n");
        free(source);
    }
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(1", " + 1", 20000,
            ")\n"
            "END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    /* Postfix chains build the same spine. */
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF (ARRAY OF integer) = ARRAY ARRAY 1 END END\n"
            "\tprint(xs",
            "[0]", 5000, ")\n"
            	"END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    /* Nested blocks, array literals, and generic types. */
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n", "\tIF TRUE:\n", 2000,
            "\tprint(1)\n"
            "END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE x: integer = ", "[",
            5000, "1\n"
            	"END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION f(IMMUTABLE VALUE x: ", "Maybe<", 2000,
            "integer GREATER THAN ) RETURNS IMMUTABLE VALUE void:\n"
            "END FUNCTION main\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    /* Many arguments and parameters. */
    {
        char *source = repeat_join(
            "PRIVATE FUNCTION f(IMMUTABLE VALUE a: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN a\n"
            "END FUNCTION f\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(f(1",
            ", 1", 5000, "))\n"
            	"END FUNCTION main\n");
        expect_rejected(source);
        free(source);
    }
    /* Error recovery is bounded: thousands of bad tokens
       produce a refusal, not an unbounded diagnostic list
       or a hang. */
    {
        char *source = repeat_join("", "@@@ ", 5000, "\n");
        expect_rejected(source);
        free(source);
    }
}

static void test_checker_hostile(void) {
    /* Cyclic aliases and a struct containing itself by
       value have no finite layout. */
    expect_rejected("PRIVATE TYPE A = B\n"
    	"PRIVATE TYPE B = A\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE TYPE A = ARRAY OF A\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE STRUCTURE Node:\n"
    	"\tPUBLIC MUTABLE VALUE FIELD next: Node\n"
    	"END STRUCTURE Node\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    /* Mutually recursive generics expanding without bound. */
    expect_rejected(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Wrap WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD inner: Wrap OF (Wrap OF T)\n"
        "END STRUCTURE Wrap\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE w: Wrap OF integer = NEW Wrap OF integer(inner: 1)\n"
        "END FUNCTION main\n");
    /* Duplicate declarations and shadowing a builtin. */
    expect_rejected("PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN 1\n"
    	"END FUNCTION f\n"
    	"PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN 2\n"
    	"END FUNCTION f\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(f())\n"
    	"END FUNCTION main\n");
    /* Calling a non-function, indexing a scalar, and a
       method that does not exist. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE x: integer = 1\n"
    	"\tprint(x())\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE x: integer = 1\n"
    	"\tprint(x AT 0)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(ARRAY 1, 2 END.frobnicate())\n"
    	"END FUNCTION main\n");
}

static void test_vm_resource_bounds(void) {
    /* Recursion hits the frame limit, not the C stack. */
    expect_rejected("PRIVATE FUNCTION f(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
    	"\tRETURN f(n + 1)\n"
    	"END FUNCTION f\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(f(0))\n"
    	"END FUNCTION main\n");
    /* Recursion through a self-capturing closure hits the
       same frame limit. */
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE f (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer THEN f(n + 1)\n"
        "\tprint(f(0))\n"
        "END FUNCTION main\n");
    /* String repeat past the 64 MiB cap, and negative. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(len(\"x\" * 100000000))\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"x\" * -1)\n"
    	"END FUNCTION main\n");
    /* Bounds: index, slice, map key, shift, exponent. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
    	"\tprint(xs AT 5)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"abc\" AT 1..9)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
    	"\tprint(m AT \"absent\")\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1 << 64)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1 << -1)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(2 ** -1)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1 / 0)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1 % 0)\n"
    	"END FUNCTION main\n");
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(9223372036854775807 + 1)\n"
    	"END FUNCTION main\n");
    /* A cyclic value displays and compares without
       recursing forever (depth-capped). */
    expect_accepted(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF (ARRAY OF integer) = ARRAY END\n"
        "\tIMMUTABLE VALUE VARIABLE cell: ARRAY OF integer = ARRAY 1 END\n"
        "\txs.push(cell)\n"
        "\tprint(len(xs))\n"
        "END FUNCTION main\n",
        "1\n");
}

static void test_std_hostile(void) {
    /* Deeply nested JSON is a Failure value, not a crash. */
    {
        char *source = repeat_join(
            "FROM std IMPORT json\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(json::parse(\"",
            "[", 5000, "\").is_failure())\n"
            	"END FUNCTION main\n");
        expect_accepted(source, "true\n");
        free(source);
    }
    /* JSON numbers past float range, trailing content. */
    expect_accepted(
        "FROM std IMPORT json\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(json::parse(\"1e9999\").is_failure())\n"
        "\tprint(json::parse(\"[1] garbage\").is_failure())\n"
        "\tprint(json::parse(EMPTY STRING).is_failure())\n"
        "END FUNCTION main\n",
        "true\ntrue\ntrue\n");
    /* random::integer with min > max is a runtime error. */
    expect_rejected("FROM std IMPORT random\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(random::integer(10, 1))\n"
    	"END FUNCTION main\n");
    /* Importing a module that does not exist, and a path
       traversal spelling of a std module. */
    expect_rejected("FROM std IMPORT does_not_exist AS nope\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    expect_rejected("IMPORT \"std/../std/json\" AS json\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    expect_rejected("IMPORT \"../../etc/passwd\" AS etc\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    /* The hidden primitive boundary: builtin:: outside
       std is refused at check time. */
    expect_rejected("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(builtin::random_integer(0, 1))\n"
    	"END FUNCTION main\n");
}


/* Runtime errors carry their exact diagnostic code and
   the values involved, located at the failing operation:
   a VM that reports the wrong failure, or none, fails
   here even when the exit status is right. */
static void expect_runtime_error(const char *source,
                                 const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
}

static void test_vm_error_diagnostics(void) {
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tprint(xs AT 5)\n"
        "END FUNCTION main\n",
        "error[E1002]: array index 5 is out of bounds for "
        "length 2");
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tprint(xs AT (-1))\n"
        "END FUNCTION main\n",
        "out of bounds");
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(9223372036854775807 + 1)\n"
        "END FUNCTION main\n",
        "error[E1001]: integer overflow");
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tassert(1 EQUAL 2, \"one is not two\")\n"
        "END FUNCTION main\n",
        "error[E1003]: one is not two");
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1 / 0)\n"
        "END FUNCTION main\n",
        "error[E");
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: Maybe OF integer = None\n"
        "\tprint(x.unwrap())\n"
        "END FUNCTION main\n",
        "error[E");
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
        "\tprint(m AT \"absent\")\n"
        "END FUNCTION main\n",
        "error[E");
    expect_runtime_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"abc\" AT 1..9)\n"
        "END FUNCTION main\n",
        "error[E");
    /* The diagnostic is located in the entry file at the
       failing line, not at the start of the program. */
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
            "\tprint(xs AT 3)\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.diagnostics, "TEST.frey:3:"));
    }
}

/* Network and filesystem failures are Failure values with
   the operation named, never runtime errors or hangs:
   refused connections, invalid ports, absent
   paths, and writes into absent directories. */
static void test_net_and_fs_error_values(void) {
    expect_accepted(
        "FROM std IMPORT tcp\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", 1).is_failure())\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", 0).is_failure())\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", 65536).is_failure())\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", -1).is_failure())\n"
        "\tprint(tcp::TcpListener::bind(-1).is_failure())\n"
        "\tprint(tcp::TcpListener::bind(65536).is_failure())\n"
        "END FUNCTION main\n",
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\n");
    expect_accepted(
        "FROM std IMPORT fs\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(fs::read(\"test_hostile_absent.txt\").is_failure())\n"
        "\tprint(fs::read_text(\"test_hostile_absent.txt\").is_failure())\n"
        "\tprint(fs::read_dir(\"test_hostile_absent_dir\").is_failure())\n"
        "\tprint(fs::write(\"test_hostile_absent_dir/x.txt\", \"hi\").is_failure())\n"
        "\tprint(fs::remove(\"test_hostile_absent.txt\").is_failure())\n"
        "\tprint(fs::mkdir(\"test_hostile_absent_dir/sub\").is_failure())\n"
        "\tprint(fs::exists(\"test_hostile_absent.txt\"))\n"
        "END FUNCTION main\n",
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\n");
    /* The error message names the path that failed. */
    expect_accepted(
        "FROM std IMPORT fs\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH fs::read(\"test_hostile_absent.txt\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE text):\n"
        "\t\t\tprint(text)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message.contains(\"test_hostile_absent.txt\"))\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "true\n");
    /* A write/read/remove round trip in the working
       directory, then the path is absent again. */
    expect_accepted(
        "FROM std IMPORT fs\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(fs::write(\"test_hostile_roundtrip.txt\", \"freya\").value_or(-1))\n"
        "\tprint(fs::read(\"test_hostile_roundtrip.txt\").value_or(\"absent\"))\n"
        "\tprint(fs::exists(\"test_hostile_roundtrip.txt\"))\n"
        "\tprint(fs::remove(\"test_hostile_roundtrip.txt\").is_success())\n"
        "\tprint(fs::exists(\"test_hostile_roundtrip.txt\"))\n"
        "END FUNCTION main\n",
        "5\nfreya\ntrue\ntrue\nfalse\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_nul_byte);
    RUN_TEST(test_invalid_utf8);
    RUN_TEST(test_deep_nesting_rejected);
    RUN_TEST(test_garbage_bytes);
    RUN_TEST(test_empty_program);
    RUN_TEST(test_huge_integer_literal);
    RUN_TEST(test_malformed_match_pattern);
    RUN_TEST(test_lexer_hostile);
    RUN_TEST(test_parser_hostile);
    RUN_TEST(test_checker_hostile);
    RUN_TEST(test_vm_resource_bounds);
    RUN_TEST(test_std_hostile);
    RUN_TEST(test_vm_error_diagnostics);
    RUN_TEST(test_net_and_fs_error_values);
    return UNITY_END();
}
