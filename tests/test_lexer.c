#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static FreyaLexResult lex(const char *source, FreyaArena *arena,
                          FreyaDiagList *diags) {
    freya_diag_init(diags);
    return freya_lex(arena, source, strlen(source), diags);
}

static void test_keywords_and_symbols(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result =
        lex("function greet(name: string) -> void:", arena, &diags);
    TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_FUNCTION,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 0))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_IDENT,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 1))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_ARROW,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 7))->kind);
    freya_arena_free(arena);
}

static void test_range_lexes_as_dotdot(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result = lex("0..10", arena, &diags);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_INT,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 0))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_DOTDOT,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 1))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_INT,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 2))->kind);
    freya_arena_free(arena);
}

static void test_float_literal(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result = lex("1.5e2", arena, &diags);
    FreyaToken *token = (FreyaToken *)freya_vec_get(&result.tokens, 0);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_FLOAT, token->kind);
    TEST_ASSERT_TRUE(token->float_value > 149.999 && token->float_value < 150.001);
    freya_arena_free(arena);
}

static void test_string_escapes(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result = lex("\"a\\nb\\0c\"", arena, &diags);
    FreyaToken *token = (FreyaToken *)freya_vec_get(&result.tokens, 0);
    TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
    TEST_ASSERT_EQUAL_UINT(5, token->text_length);
    TEST_ASSERT_EQUAL_CHAR('\n', token->text[1]);
    TEST_ASSERT_EQUAL_CHAR('\0', token->text[3]);
    freya_arena_free(arena);
}

static void test_comment_and_newline(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result = lex("# note\nlet", arena, &diags);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_NEWLINE,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 0))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_LET,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 1))->kind);
    freya_arena_free(arena);
}

static void test_unterminated_string(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    lex("\"abc", arena, &diags);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
}

static void test_invalid_escape(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    lex("\"a\\qb\"", arena, &diags);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_keywords_and_symbols);
    RUN_TEST(test_range_lexes_as_dotdot);
    RUN_TEST(test_float_literal);
    RUN_TEST(test_string_escapes);
    RUN_TEST(test_comment_and_newline);
    RUN_TEST(test_unterminated_string);
    RUN_TEST(test_invalid_escape);
    return UNITY_END();
}
