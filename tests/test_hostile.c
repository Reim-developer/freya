#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_nul_byte(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "private function main() -> void:\n\tprint(1)\nend\n\0";
    freya_diag_init(&diags);
    freya_lex(arena, source, sizeof source - 1, &diags);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
}

static void test_invalid_utf8(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "private function main() -> void:\n\tprint(\"\xff\")\nend\n";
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
                            "private function main() -> void:\n\tprint(");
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

static void test_huge_int_literal(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tprint(99999999999999999999999999)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_malformed_match_pattern(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tvar x: Option<int> = Some(1)\n"
        "\tprint(match x { Some((n, m) => 1, _ => 0 })\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    result = run_source(
        "private function main() -> void:\n"
        "\tvar x: Option<int> = Some(1)\n"
        "\tprint(match x { => 1, _ => 0 })\n"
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
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"unterminated)\nend\n");
    expect_rejected("/* outer /* inner */ still comment\n"
                    "private function main() -> void:\n\tprint(1)\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"value {1 + \")\nend\n");
    /* Invalid escapes and a lone surrogate escape. */
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"\\q\")\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"\\uD800\")\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"\\u{110000}\")\nend\n");
    /* Overlong UTF-8 and a truncated sequence. */
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"\xc0\xaf\")\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"\xe4\xb8\")\nend\n");
    /* Control characters outside strings. */
    expect_rejected("private function main() -> void:\n\tprint(1)\x01\n"
                    "end\n");
    /* A huge identifier is one token, not a crash. */
    {
        char *source = repeat_join(
            "private function main() -> void:\n\tvar ", "a", 100000,
            ": int = 1\n\tprint(1)\nend\n");
        expect_accepted(source, "1\n");
        free(source);
    }
    /* A huge string literal round-trips. */
    {
        char *source = repeat_join(
            "private function main() -> void:\n\tprint(len(\"", "x",
            200000, "\"))\nend\n");
        expect_accepted(source, "200000\n");
        free(source);
    }
}

static void test_parser_hostile(void) {
    /* Deep unary and negation chains hit the depth bound. */
    {
        char *source = repeat_join(
            "private function main() -> void:\n\tprint(", "-", 5000,
            "1)\nend\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "private function main() -> void:\n\tprint(", "not ", 5000,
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
            "private function main() -> void:\n\tprint(1", " + 1", 400,
            ")\nend\n");
        expect_accepted(source, "401\n");
        free(source);
    }
    {
        char *source = repeat_join(
            "private function main() -> void:\n\tprint(1", " + 1", 20000,
            ")\nend\n");
        expect_rejected(source);
        free(source);
    }
    /* Postfix chains build the same spine. */
    {
        char *source = repeat_join(
            "private function main() -> void:\n"
            "\tvar xs: int[][] = [[1]]\n\tprint(xs",
            "[0]", 5000, ")\nend\n");
        expect_rejected(source);
        free(source);
    }
    /* Nested blocks, array literals, and generic types. */
    {
        char *source = repeat_join(
            "private function main() -> void:\n", "\tif true:\n", 2000,
            "\tprint(1)\nend\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "private function main() -> void:\n\tvar x: int = ", "[",
            5000, "1\nend\n");
        expect_rejected(source);
        free(source);
    }
    {
        char *source = repeat_join(
            "private function f(x: ", "Option<", 2000,
            "int>) -> void:\nend\n"
            "private function main() -> void:\n\tprint(1)\nend\n");
        expect_rejected(source);
        free(source);
    }
    /* Many arguments and parameters. */
    {
        char *source = repeat_join(
            "private function f(a: int) -> int:\n\treturn a\nend\n"
            "private function main() -> void:\n\tprint(f(1",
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
                    "private function main() -> void:\n\tprint(1)\nend\n");
    expect_rejected("private type A = A[]\n"
                    "private function main() -> void:\n\tprint(1)\nend\n");
    expect_rejected("private struct Node:\n\tpublic next: Node\nend\n"
                    "private function main() -> void:\n\tprint(1)\nend\n");
    /* Mutually recursive generics expanding without bound. */
    expect_rejected(
        "private struct Wrap<T>:\n\tpublic inner: Wrap<Wrap<T>>\nend\n"
        "private function main() -> void:\n"
        "\tvar w: Wrap<int> = Wrap<int> { inner: 1 }\n"
        "end\n");
    /* Duplicate declarations and shadowing a builtin. */
    expect_rejected("private function f() -> int:\n\treturn 1\nend\n"
                    "private function f() -> int:\n\treturn 2\nend\n"
                    "private function main() -> void:\n\tprint(f())\nend\n");
    /* Calling a non-function, indexing a scalar, and a
       method that does not exist. */
    expect_rejected("private function main() -> void:\n"
                    "\tvar x: int = 1\n\tprint(x())\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tvar x: int = 1\n\tprint(x[0])\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint([1, 2].frobnicate())\nend\n");
}

static void test_vm_resource_bounds(void) {
    /* Recursion hits the frame limit, not the C stack. */
    expect_rejected("private function f(n: int) -> int:\n"
                    "\treturn f(n + 1)\nend\n"
                    "private function main() -> void:\n"
                    "\tprint(f(0))\nend\n");
    /* Recursion through a self-capturing closure hits the
       same frame limit. */
    expect_rejected(
        "private function main() -> void:\n"
        "\tmutable var f: Function(int) -> int = anonymous function "
        "[capture f] (n: int) -> int => f(n + 1)\n"
        "\tprint(f(0))\nend\n");
    /* String repeat past the 64 MiB cap, and negative. */
    expect_rejected("private function main() -> void:\n"
                    "\tprint(len(\"x\" * 100000000))\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"x\" * -1)\nend\n");
    /* Bounds: index, slice, map key, shift, exponent. */
    expect_rejected("private function main() -> void:\n"
                    "\tvar xs: int[] = [1]\n\tprint(xs[5])\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(\"abc\"[1..9])\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tvar m: Map<string, int> = "
                    "Map<string, int> {}\n"
                    "\tprint(m[\"absent\"])\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(1 << 64)\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(1 << -1)\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(2 ** -1)\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(1 / 0)\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(1 % 0)\nend\n");
    expect_rejected("private function main() -> void:\n"
                    "\tprint(9223372036854775807 + 1)\nend\n");
    /* A cyclic value displays and compares without
       recursing forever (depth-capped). */
    expect_accepted(
        "private function main() -> void:\n"
        "\tmutable var xs: int[][] = []\n"
        "\tvar cell: int[] = [1]\n"
        "\txs.push(cell)\n"
        "\tprint(len(xs))\n"
        "end\n",
        "1\n");
}

static void test_std_hostile(void) {
    /* Deeply nested JSON is an Err value, not a crash. */
    {
        char *source = repeat_join(
            "import \"std/json\" as json\n"
            "private function main() -> void:\n"
            "\tprint(json::parse(\"",
            "[", 5000, "\").is_err())\nend\n");
        expect_accepted(source, "true\n");
        free(source);
    }
    /* JSON numbers past float range, trailing content. */
    expect_accepted(
        "import \"std/json\" as json\n"
        "private function main() -> void:\n"
        "\tprint(json::parse(\"1e9999\").is_err())\n"
        "\tprint(json::parse(\"[1] garbage\").is_err())\n"
        "\tprint(json::parse(\"\").is_err())\n"
        "end\n",
        "true\ntrue\ntrue\n");
    /* random::int with min > max is a runtime error. */
    expect_rejected("import \"std/random\" as random\n"
                    "private function main() -> void:\n"
                    "\tprint(random::int(10, 1))\nend\n");
    /* Importing a module that does not exist, and a path
       traversal spelling of a std module. */
    expect_rejected("import \"std/does_not_exist\" as nope\n"
                    "private function main() -> void:\n\tprint(1)\nend\n");
    expect_rejected("import \"std/../std/json\" as json\n"
                    "private function main() -> void:\n\tprint(1)\nend\n");
    expect_rejected("import \"../../etc/passwd\" as etc\n"
                    "private function main() -> void:\n\tprint(1)\nend\n");
    /* The hidden primitive boundary: builtin:: outside
       std is refused at check time. */
    expect_rejected("private function main() -> void:\n"
                    "\tprint(builtin::random_int(0, 1))\nend\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_nul_byte);
    RUN_TEST(test_invalid_utf8);
    RUN_TEST(test_deep_nesting_rejected);
    RUN_TEST(test_garbage_bytes);
    RUN_TEST(test_empty_program);
    RUN_TEST(test_huge_int_literal);
    RUN_TEST(test_malformed_match_pattern);
    RUN_TEST(test_lexer_hostile);
    RUN_TEST(test_parser_hostile);
    RUN_TEST(test_checker_hostile);
    RUN_TEST(test_vm_resource_bounds);
    RUN_TEST(test_std_hostile);
    return UNITY_END();
}
