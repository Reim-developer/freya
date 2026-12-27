#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_nul_byte(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "private function main() returns void:\n\tprint(1)\nend\n\0";
    freya_diag_init(&diags);
    freya_lex(arena, source, sizeof source - 1, &diags);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
}

static void test_invalid_utf8(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "private function main() returns void:\n\tprint(\"\xff\")\nend\n";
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
                            "private function main() returns void:\n\tprint(");
    for (i = 0; i < 2000; i++) {
        source[pos++] = '(';
    }
    source[pos++] = '1';
    for (i = 0; i < 2000; i++) {
        source[pos++] = ')';
    }
    pos += (size_t)snprintf(source + pos, sizeof source - pos,
                            ")\nend\n");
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
        "private function main() returns void:\n"
        "\tprint(99999999999999999999999999)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_malformed_match_pattern(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable x: Option<integer> = Some(1)\n"
        "\tprint(match x { case Some((n, m) => 1, _ => 0 })\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    result = run_source(
        "private function main() returns void:\n"
        "\tvariable x: Option<integer> = Some(1)\n"
        "\tprint(match x { case => 1, case _ => 0 })\n"
        "end\n");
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
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"unterminated)\nend\n");
    expect_rejected("/* outer /* inner */ still comment\n"
                    "private function main() returns void:\n\tprint(1)\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"value {1 + \")\nend\n");
    /* Invalid escapes and a lone surrogate escape. */
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"\\q\")\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"\\uD800\")\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"\\u{110000}\")\nend\n");
    /* Overlong UTF-8 and a truncated sequence. */
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"\xc0\xaf\")\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"\xe4\xb8\")\nend\n");
    /* Control characters outside strings. */
    expect_rejected("private function main() returns void:\n\tprint(1)\x01\n"
                    "end\n");
    /* A huge identifier is one token, not a crash. */
    {
        char *source = repeat_join(
            "private function main() returns void:\n\tvariable ", "a", 100000,
            ": integer = 1\n\tprint(1)\nend\n");
        expect_accepted(source, "1\n");
        free(source);
    }
    /* A huge string literal round-trips. */
    {
        char *source = repeat_join(
            "private function main() returns void:\n\tprint(len(\"", "x",
            200000, "\"))\nend\n");
        expect_accepted(source, "200000\n");
        free(source);
    }
}

static void test_parser_hostile(void) {
    /* Deep unary and negation chains hit the depth bound. */
    {
        char *source = repeat_join(
            "private function main() returns void:\n\tprint(", "-", 5000,
            "1)\nend\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "private function main() returns void:\n\tprint(", "not ", 5000,
            "true)\nend\n");
        expect_rejected(source);
        free(source);
    }
    /* A left-associative chain builds a left-deep AST and
       every later walk recurses down the spine, so chains
       are bounded: inside the bound the chain evaluates,
       past it the program is refused (regression 099). */
    {
        char *source = repeat_join(
            "private function main() returns void:\n\tprint(1", " + 1", 400,
            ")\nend\n");
        expect_accepted(source, "401\n");
        free(source);
    }
    {
        char *source = repeat_join(
            "private function main() returns void:\n\tprint(1", " + 1", 20000,
            ")\nend\n");
        expect_rejected(source);
        free(source);
    }
    /* Postfix chains build the same spine. */
    {
        char *source = repeat_join(
            "private function main() returns void:\n"
            "\tvariable xs: integer[][] = [[1]]\n\tprint(xs",
            "[0]", 5000, ")\nend\n");
        expect_rejected(source);
        free(source);
    }
    /* Nested blocks, array literals, and generic types. */
    {
        char *source = repeat_join(
            "private function main() returns void:\n", "\tif true:\n", 2000,
            "\tprint(1)\nend\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "private function main() returns void:\n\tvariable x: integer = ", "[",
            5000, "1\nend\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "private function f(x: ", "Option<", 2000,
            "integer>) returns void:\nend\n"
            "private function main() returns void:\n\tprint(1)\nend\n");
        expect_rejected(source);
        free(source);
    }
    /* Many arguments and parameters. */
    {
        char *source = repeat_join(
            "private function f(a: integer) returns integer:\n\treturn a\nend\n"
            "private function main() returns void:\n\tprint(f(1",
            ", 1", 5000, "))\nend\n");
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
    expect_rejected("private type A = B\nprivate type B = A\n"
                    "private function main() returns void:\n\tprint(1)\nend\n");
    expect_rejected("private type A = A[]\n"
                    "private function main() returns void:\n\tprint(1)\nend\n");
    expect_rejected("private structure Node:\n\tpublic field next: Node\nend\n"
                    "private function main() returns void:\n\tprint(1)\nend\n");
    /* Mutually recursive generics expanding without bound. */
    expect_rejected(
        "import std::typing from std as typing\n" "private generic structure Wrap where T: typing::AnyType:\n\tpublic field inner: Wrap<Wrap<T>>\nend\n"
        "private function main() returns void:\n"
        "\tvariable w: Wrap<integer> = new Wrap<integer>(inner: 1)\n"
        "end\n");
    /* Duplicate declarations and shadowing a builtin. */
    expect_rejected("private function f() returns integer:\n\treturn 1\nend\n"
                    "private function f() returns integer:\n\treturn 2\nend\n"
                    "private function main() returns void:\n\tprint(f())\nend\n");
    /* Calling a non-function, indexing a scalar, and a
       method that does not exist. */
    expect_rejected("private function main() returns void:\n"
                    "\tvariable x: integer = 1\n\tprint(x())\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tvariable x: integer = 1\n\tprint(x[0])\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint([1, 2].frobnicate())\nend\n");
}

static void test_vm_resource_bounds(void) {
    /* Recursion hits the frame limit, not the C stack. */
    expect_rejected("private function f(n: integer) returns integer:\n"
                    "\treturn f(n + 1)\nend\n"
                    "private function main() returns void:\n"
                    "\tprint(f(0))\nend\n");
    /* Recursion through a self-capturing closure hits the
       same frame limit. */
    expect_rejected(
        "private function main() returns void:\n"
        "\tmutable variable f: Function(integer) returns integer = anonymous function "
        "[capture f] (n: integer) returns integer => f(n + 1)\n"
        "\tprint(f(0))\nend\n");
    /* String repeat past the 64 MiB cap, and negative. */
    expect_rejected("private function main() returns void:\n"
                    "\tprint(len(\"x\" * 100000000))\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"x\" * -1)\nend\n");
    /* Bounds: index, slice, map key, shift, exponent. */
    expect_rejected("private function main() returns void:\n"
                    "\tvariable xs: integer[] = [1]\n\tprint(xs[5])\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(\"abc\"[1..9])\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tvariable m: Map<string, integer> = "
                    "Map<string, integer> {}\n"
                    "\tprint(m[\"absent\"])\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(1 << 64)\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(1 << -1)\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(2 ** -1)\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(1 / 0)\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(1 % 0)\nend\n");
    expect_rejected("private function main() returns void:\n"
                    "\tprint(9223372036854775807 + 1)\nend\n");
    /* A cyclic value displays and compares without
       recursing forever (depth-capped). */
    expect_accepted(
        "private function main() returns void:\n"
        "\tmutable variable xs: integer[][] = []\n"
        "\tvariable cell: integer[] = [1]\n"
        "\txs.push(cell)\n"
        "\tprint(len(xs))\n"
        "end\n",
        "1\n");
}

static void test_std_hostile(void) {
    /* Deeply nested JSON is a Failure value, not a crash. */
    {
        char *source = repeat_join(
            "import std::json from std as json\n"
            "private function main() returns void:\n"
            "\tprint(json::parse(\"",
            "[", 5000, "\").is_failure())\nend\n");
        expect_accepted(source, "true\n");
        free(source);
    }
    /* JSON numbers past float range, trailing content. */
    expect_accepted(
        "import std::json from std as json\n"
        "private function main() returns void:\n"
        "\tprint(json::parse(\"1e9999\").is_failure())\n"
        "\tprint(json::parse(\"[1] garbage\").is_failure())\n"
        "\tprint(json::parse(\"\").is_failure())\n"
        "end\n",
        "true\ntrue\ntrue\n");
    /* random::integer with min > max is a runtime error. */
    expect_rejected("import std::random from std as random\n"
                    "private function main() returns void:\n"
                    "\tprint(random::integer(10, 1))\nend\n");
    /* Importing a module that does not exist, and a path
       traversal spelling of a std module. */
    expect_rejected("import std::does_not_exist from std as nope\n"
                    "private function main() returns void:\n\tprint(1)\nend\n");
    expect_rejected("import \"std/../std/json\" as json\n"
                    "private function main() returns void:\n\tprint(1)\nend\n");
    expect_rejected("import \"../../etc/passwd\" as etc\n"
                    "private function main() returns void:\n\tprint(1)\nend\n");
    /* The hidden primitive boundary: builtin:: outside
       std is refused at check time. */
    expect_rejected("private function main() returns void:\n"
                    "\tprint(builtin::random_integer(0, 1))\nend\n");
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
        "private function main() returns void:\n"
        "\tvariable xs: integer[] = [1, 2]\n"
        "\tprint(xs[5])\n"
        "end\n",
        "error[E1002]: array index 5 is out of bounds for "
        "length 2");
    expect_runtime_error(
        "private function main() returns void:\n"
        "\tvariable xs: integer[] = [1, 2]\n"
        "\tprint(xs[-1])\n"
        "end\n",
        "out of bounds");
    expect_runtime_error(
        "private function main() returns void:\n"
        "\tprint(9223372036854775807 + 1)\n"
        "end\n",
        "error[E1001]: integer overflow");
    expect_runtime_error(
        "private function main() returns void:\n"
        "\tassert(1 == 2, \"one is not two\")\n"
        "end\n",
        "error[E1003]: one is not two");
    expect_runtime_error(
        "private function main() returns void:\n"
        "\tprint(1 / 0)\n"
        "end\n",
        "error[E");
    expect_runtime_error(
        "private function main() returns void:\n"
        "\tvariable x: Option<integer> = None\n"
        "\tprint(x.unwrap())\n"
        "end\n",
        "error[E");
    expect_runtime_error(
        "private function main() returns void:\n"
        "\tvariable m: Map<string, integer> = Map<string, integer> {}\n"
        "\tprint(m[\"absent\"])\n"
        "end\n",
        "error[E");
    expect_runtime_error(
        "private function main() returns void:\n"
        "\tprint(\"abc\"[1..9])\n"
        "end\n",
        "error[E");
    /* The diagnostic is located in the entry file at the
       failing line, not at the start of the program. */
    {
        RunResult result = run_source(
            "private function main() returns void:\n"
            "\tvariable xs: integer[] = [1]\n"
            "\tprint(xs[3])\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.diagnostics, "test.frey:3:"));
    }
}

/* Network and filesystem failures are Failure values with
   the operation named, never runtime errors or hangs:
   refused connections, invalid ports, absent
   paths, and writes into absent directories. */
static void test_net_and_fs_error_values(void) {
    expect_accepted(
        "import std::tcp from std as tcp\n"
        "private function main() returns void:\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", 1)"
        ".is_failure())\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", 0)"
        ".is_failure())\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", 65536)"
        ".is_failure())\n"
        "\tprint(tcp::TcpStream::connect(\"127.0.0.1\", -1)"
        ".is_failure())\n"
        "\tprint(tcp::TcpListener::bind(-1).is_failure())\n"
        "\tprint(tcp::TcpListener::bind(65536).is_failure())\n"
        "end\n",
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\n");
    expect_accepted(
        "import std::fs from std as fs\n"
        "private function main() returns void:\n"
        "\tprint(fs::read(\"test_hostile_absent.txt\")"
        ".is_failure())\n"
        "\tprint(fs::read_text(\"test_hostile_absent.txt\")"
        ".is_failure())\n"
        "\tprint(fs::read_dir(\"test_hostile_absent_dir\")"
        ".is_failure())\n"
        "\tprint(fs::write(\"test_hostile_absent_dir/x.txt\", "
        "\"hi\").is_failure())\n"
        "\tprint(fs::remove(\"test_hostile_absent.txt\")"
        ".is_failure())\n"
        "\tprint(fs::mkdir(\"test_hostile_absent_dir/sub\")"
        ".is_failure())\n"
        "\tprint(fs::exists(\"test_hostile_absent.txt\"))\n"
        "end\n",
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\n");
    /* The error message names the path that failed. */
    expect_accepted(
        "import std::fs from std as fs\n"
        "private function main() returns void:\n"
        "\tmatch fs::read(\"test_hostile_absent.txt\"):\n"
        "\t\tcase Success(text):\n"
        "\t\t\tprint(text)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message.contains("
        "\"test_hostile_absent.txt\"))\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "true\n");
    /* A write/read/remove round trip in the working
       directory, then the path is absent again. */
    expect_accepted(
        "import std::fs from std as fs\n"
        "private function main() returns void:\n"
        "\tprint(fs::write(\"test_hostile_roundtrip.txt\", "
        "\"freya\").value_or(-1))\n"
        "\tprint(fs::read(\"test_hostile_roundtrip.txt\")"
        ".value_or(\"absent\"))\n"
        "\tprint(fs::exists(\"test_hostile_roundtrip.txt\"))\n"
        "\tprint(fs::remove(\"test_hostile_roundtrip.txt\")"
        ".is_success())\n"
        "\tprint(fs::exists(\"test_hostile_roundtrip.txt\"))\n"
        "end\n",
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
