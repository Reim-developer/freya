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
        lex("PRIVATE FUNCTION greet(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE void:", arena, &diags);
    TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_PRIVATE,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 0))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_FUNCTION,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 1))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_IDENT,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 2))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_IDENT,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 8))->kind);
    freya_arena_free(arena);
}

static void test_range_lexes_as_dotdot(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result = lex("0..10", arena, &diags);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_INTEGER,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 0))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_DOTDOT,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 1))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_INTEGER,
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
    FreyaLexResult result = lex("/* note */\nlet", arena, &diags);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_NEWLINE,
                          ((FreyaToken *)freya_vec_get(&result.tokens, 0))->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_IDENT,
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

/* Newline handling: LF, CRLF, and CR are each one line break and
   one newline token, so a program lexes identically whatever line
   endings its file carries. These tests pin token kinds, spans,
   and diagnostics exactly for every form. */

static const FreyaToken *token_at(const FreyaLexResult *result,
                                  size_t index) {
    return (const FreyaToken *)freya_vec_get(&result->tokens, index);
}

static const FreyaDiag *diag_at(const FreyaDiagList *diags,
                                size_t index) {
    return (const FreyaDiag *)freya_vec_get(&diags->items, index);
}

/* Float literal range: overflow to infinity is one E0106
   over the whole literal with the token value poisoned to
   zero, for the plain and f32 forms alike; the largest
   finite values, subnormals, and underflow to zero lex
   clean. The f32 edge below the overflow threshold is
   finite: converting through binary64 would double-round
   it to infinity. */
static void test_float_literal_range(void) {
    static const char *const overflow[] = {
        "1e309", "1.7976931348623159e308", "1e309f32",
        "3.4028236e38f32",
    };
    static const char *const finite[] = {
        "1.7976931348623157e308", "1.7976931348623158e308",
        "5e-324", "1e-400", "0e999999",
        "3.4028235677973366e38f32", "1.4e-45f32",
        "7.006492321624086e-46f32", "1e-50f32",
    };
    size_t i;
    for (i = 0; i < sizeof overflow / sizeof overflow[0]; i++) {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult result = lex(overflow[i], arena, &diags);
        const FreyaToken *token = token_at(&result, 0);
        TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
        TEST_ASSERT_EQUAL_UINT(1, diags.items.count);
        TEST_ASSERT_EQUAL_STRING("E0106",
                                 diag_at(&diags, 0)->code_name);
        TEST_ASSERT_EQUAL_UINT(strlen(overflow[i]),
                               diag_at(&diags, 0)->span.length);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_FLOAT, token->kind);
        TEST_ASSERT_TRUE(token->float_value == 0.0);
        freya_arena_free(arena);
    }
    for (i = 0; i < sizeof finite / sizeof finite[0]; i++) {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        lex(finite[i], arena, &diags);
        TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                                  finite[i]);
        freya_arena_free(arena);
    }
}

static const char *const NEWLINE_FORMS[] = {"\n", "\r\n", "\r"};

static void test_newline_forms_lex_identically(void) {
    size_t form;
    for (form = 0; form < 3; form++) {
        const char *eol = NEWLINE_FORMS[form];
        char source[64];
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult result;
        const FreyaToken *newline;
        const FreyaToken *second;
        const FreyaToken *eof;
        snprintf(source, sizeof source, "VARIABLE x = 1%slet y = 2%s",
                 eol, eol);
        result = lex(source, arena, &diags);
        TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
        /* variable x = 1 NEWLINE let y = 2 NEWLINE EOF */
        TEST_ASSERT_EQUAL_UINT(11, result.tokens.count);
        newline = token_at(&result, 4);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_NEWLINE, newline->kind);
        TEST_ASSERT_EQUAL_UINT(1, newline->span.line);
        TEST_ASSERT_EQUAL_UINT(15, newline->span.column);
        TEST_ASSERT_EQUAL_UINT(strlen(eol), newline->span.length);
        second = token_at(&result, 5);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_IDENT, second->kind);
        TEST_ASSERT_EQUAL_UINT(2, second->span.line);
        TEST_ASSERT_EQUAL_UINT(1, second->span.column);
        eof = token_at(&result, 10);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_EOF, eof->kind);
        TEST_ASSERT_EQUAL_UINT(3, eof->span.line);
        TEST_ASSERT_EQUAL_UINT(1, eof->span.column);
        freya_arena_free(arena);
    }
}

static void test_mixed_newline_forms(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result =
        lex("VARIABLE a = 1\r\n"
        	"VARIABLE b = 2\rlet c = 3\n"
        	"VARIABLE d = 4", arena,
            &diags);
    TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
    TEST_ASSERT_EQUAL_UINT(2, token_at(&result, 5)->span.line);
    TEST_ASSERT_EQUAL_UINT(3, token_at(&result, 10)->span.line);
    TEST_ASSERT_EQUAL_UINT(4, token_at(&result, 15)->span.line);
    /* Final line without a newline: EOF stays on line 4. */
    TEST_ASSERT_EQUAL_INT(FREYA_TOK_EOF, token_at(&result, 19)->kind);
    TEST_ASSERT_EQUAL_UINT(4, token_at(&result, 19)->span.line);
    TEST_ASSERT_EQUAL_UINT(15, token_at(&result, 19)->span.column);
    freya_arena_free(arena);
}

static void test_blank_lines_count_each_break(void) {
    static const char *const sources[] = {
        "a\n\nb", "a\r\n\r\nb", "a\r\rb", "a\n\rb", "a\r\n\nb",
    };
    size_t i;
    for (i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult result = lex(sources[i], arena, &diags);
        TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
        TEST_ASSERT_EQUAL_UINT(5, result.tokens.count);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_NEWLINE,
                              token_at(&result, 1)->kind);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_NEWLINE,
                              token_at(&result, 2)->kind);
        TEST_ASSERT_EQUAL_UINT(3, token_at(&result, 3)->span.line);
        TEST_ASSERT_EQUAL_UINT(1, token_at(&result, 3)->span.column);
        freya_arena_free(arena);
    }
}

static void test_comment_ends_at_any_newline(void) {
    size_t form;
    for (form = 0; form < 3; form++) {
        char source[64];
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult result;
        snprintf(source, sizeof source, "/* note */%slet", NEWLINE_FORMS[form]);
        result = lex(source, arena, &diags);
        TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
        TEST_ASSERT_EQUAL_UINT(3, result.tokens.count);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_NEWLINE,
                              token_at(&result, 0)->kind);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_IDENT, token_at(&result, 1)->kind);
        TEST_ASSERT_EQUAL_UINT(2, token_at(&result, 1)->span.line);
        freya_arena_free(arena);
    }
    /* A block comment at end of file needs no newline. */
    {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult result = lex("/* note */", arena, &diags);
        TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
        TEST_ASSERT_EQUAL_UINT(1, result.tokens.count);
        TEST_ASSERT_EQUAL_INT(FREYA_TOK_EOF, token_at(&result, 0)->kind);
        TEST_ASSERT_EQUAL_UINT(1, token_at(&result, 0)->span.line);
        freya_arena_free(arena);
    }
}

static void test_string_literal_newline_rejected(void) {
    size_t form;
    for (form = 0; form < 3; form++) {
        char source[64];
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult result;
        snprintf(source, sizeof source, "\"a%sb\"", NEWLINE_FORMS[form]);
        result = lex(source, arena, &diags);
        TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
        TEST_ASSERT_EQUAL_STRING("unterminated string literal",
                                 diag_at(&diags, 0)->message);
        TEST_ASSERT_EQUAL_UINT(1, diag_at(&diags, 0)->span.line);
        TEST_ASSERT_EQUAL_UINT(1, diag_at(&diags, 0)->span.column);
        /* The chunk before the newline holds only "a". */
        TEST_ASSERT_EQUAL_UINT(1, token_at(&result, 0)->text_length);
        TEST_ASSERT_EQUAL_CHAR('a', token_at(&result, 0)->text[0]);
        freya_arena_free(arena);
    }
}

static void test_character_literal_newline_rejected(void) {
    size_t form;
    for (form = 0; form < 3; form++) {
        char source[64];
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        snprintf(source, sizeof source, "'%s'", NEWLINE_FORMS[form]);
        lex(source, arena, &diags);
        TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
        TEST_ASSERT_EQUAL_STRING(
            "character literal must contain exactly one character",
            diag_at(&diags, 0)->message);
        TEST_ASSERT_EQUAL_UINT(1, diag_at(&diags, 0)->span.line);
        TEST_ASSERT_EQUAL_UINT(1, diag_at(&diags, 0)->span.column);
        freya_arena_free(arena);
    }
}

static void test_newline_escapes_are_data(void) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult result = lex("\"a\\nb\\rc\"", arena, &diags);
    TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
    TEST_ASSERT_EQUAL_UINT(5, token_at(&result, 0)->text_length);
    TEST_ASSERT_EQUAL_CHAR('\n', token_at(&result, 0)->text[1]);
    TEST_ASSERT_EQUAL_CHAR('\r', token_at(&result, 0)->text[3]);
    result = lex("'\\n'", arena, &diags);
    TEST_ASSERT_EQUAL_INT(10, (int)token_at(&result, 0)->integer_value);
    result = lex("'\\r'", arena, &diags);
    TEST_ASSERT_EQUAL_INT(13, (int)token_at(&result, 0)->integer_value);
    freya_arena_free(arena);
}

static void test_backslash_newline_is_not_a_continuation(void) {
    size_t form;
    for (form = 0; form < 3; form++) {
        char source[64];
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult result;
        snprintf(source, sizeof source, "\"a\\%sb\" let",
                 NEWLINE_FORMS[form]);
        result = lex(source, arena, &diags);
        TEST_ASSERT_EQUAL_UINT(1, diags.items.count);
        TEST_ASSERT_EQUAL_STRING(
            "a newline cannot follow a backslash in a string or "
            "character literal; use \\n or \\r",
            diag_at(&diags, 0)->message);
        TEST_ASSERT_EQUAL_UINT(1, diag_at(&diags, 0)->span.line);
        TEST_ASSERT_EQUAL_UINT(3, diag_at(&diags, 0)->span.column);
        TEST_ASSERT_EQUAL_UINT(1 + strlen(NEWLINE_FORMS[form]),
                               diag_at(&diags, 0)->span.length);
        /* Recovery inserts nothing and counts the line, so the
           string holds "ab" and variable is on line 2. */
        TEST_ASSERT_EQUAL_UINT(2, token_at(&result, 0)->text_length);
        TEST_ASSERT_EQUAL_STRING("ab", token_at(&result, 0)->text);
        TEST_ASSERT_EQUAL_UINT(2, token_at(&result, 1)->span.line);
        freya_arena_free(arena);
    }
}

static void test_invalid_utf8_line_after_newlines(void) {
    static const struct {
        const char *source;
        size_t line;
    } cases[] = {
        {"VARIABLE x = 1\n"
        	"\xff", 2},
        {"VARIABLE x = 1\r\n"
        	"\xff", 2},
        {"VARIABLE x = 1\r\xff", 2},
        {"VARIABLE x = 1\r\n"
        	"\r\xff", 3},
        {"VARIABLE x = 1\n"
        	"\r\n"
        	"\xff", 3},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        lex(cases[i].source, arena, &diags);
        TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
        TEST_ASSERT_EQUAL_STRING("invalid UTF-8 in source",
                                 diag_at(&diags, 0)->message);
        TEST_ASSERT_EQUAL_UINT(cases[i].line,
                               diag_at(&diags, 0)->span.line);
        TEST_ASSERT_EQUAL_UINT(1, diag_at(&diags, 0)->span.column);
        freya_arena_free(arena);
    }
}

static void test_programs_run_identically_with_any_newlines(void) {
    size_t form;
    for (form = 0; form < 3; form++) {
        const char *eol = NEWLINE_FORMS[form];
        char source[256];
        RunResult result;
        snprintf(source, sizeof source,
                 "/* heading */%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:%s"
                 "    print(\"a{1 +%s2}b\")%s"
                 "    print(\"x\\ny\")%sEND FUNCTION main%s",
                 eol, eol, eol, eol, eol, eol);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("a3b\nx\ny\n", result.output);
    }
    /* Mixed endings in one file, no trailing newline. */
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\r\n"
            "    print(1)\r    print(2)\n"
            "END FUNCTION main");
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("1\n2\n", result.output);
    }
}

static void test_diagnostic_position_with_any_newlines(void) {
    size_t form;
    for (form = 0; form < 3; form++) {
        const char *eol = NEWLINE_FORMS[form];
        char source[256];
        RunResult result;
        snprintf(source, sizeof source,
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:%s    print(unknown_name)%sEND FUNCTION main%s",
                 eol, eol, eol);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL(
            strstr(result.diagnostics, "TEST.frey:2:11: error["));
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_keywords_and_symbols);
    RUN_TEST(test_range_lexes_as_dotdot);
    RUN_TEST(test_float_literal);
    RUN_TEST(test_float_literal_range);
    RUN_TEST(test_string_escapes);
    RUN_TEST(test_comment_and_newline);
    RUN_TEST(test_unterminated_string);
    RUN_TEST(test_invalid_escape);
    RUN_TEST(test_newline_forms_lex_identically);
    RUN_TEST(test_mixed_newline_forms);
    RUN_TEST(test_blank_lines_count_each_break);
    RUN_TEST(test_comment_ends_at_any_newline);
    RUN_TEST(test_string_literal_newline_rejected);
    RUN_TEST(test_character_literal_newline_rejected);
    RUN_TEST(test_newline_escapes_are_data);
    RUN_TEST(test_backslash_newline_is_not_a_continuation);
    RUN_TEST(test_invalid_utf8_line_after_newlines);
    RUN_TEST(test_programs_run_identically_with_any_newlines);
    RUN_TEST(test_diagnostic_position_with_any_newlines);
    return UNITY_END();
}
