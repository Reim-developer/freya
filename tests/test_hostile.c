#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_nul_byte(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "function main() -> void:\n\tprint(1)\nend\n\0";
    freya_diag_init(&diags);
    freya_lex(arena, source, sizeof source - 1, &diags);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
}

static void test_invalid_utf8(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const char source[] = "function main() -> void:\n\tprint(\"\xff\")\nend\n";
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
                            "function main() -> void:\n\tprint(");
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
        "function main() -> void:\n"
        "\tprint(99999999999999999999999999)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_malformed_match_pattern(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tlet x: Option<int> = Some(1)\n"
        "\tprint(match x { 42 => 1, _ => 0 })\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    result = run_source(
        "function main() -> void:\n"
        "\tlet x: Option<int> = Some(1)\n"
        "\tprint(match x { Some(42) => 1, None => 0 })\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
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
    return UNITY_END();
}
