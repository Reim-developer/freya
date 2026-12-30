#include <string.h>

#include "../test_util.h"
#include "freya/lexer.h"
#include "unity.h"

/* Regression: a non-ASCII identifier produced one E0101 per
   UTF-8 byte with hex-byte jargon ("unexpected byte 0xe1")
   and misaligned carets: a Vietnamese name used twice was
   18 diagnostics, a long one 401 diagnostics and 155 KB of
   stderr, and nothing said identifiers are ASCII-only. One
   identifier run now produces one diagnostic naming the
   first non-ASCII character and its codepoint, spanning the
   whole run, and the run lexes as one identifier token so
   the parser does not cascade. UTF-8 in strings and comments
   is unaffected, and invalid UTF-8 stays the single E0105
   source-encoding diagnostic. */

static size_t count_occurrences(const char *text, const char *needle) {
    size_t count = 0;
    const char *at = text;
    while ((at = strstr(at, needle)) != NULL) {
        count++;
        at += strlen(needle);
    }
    return count;
}

/* Lexes source and returns the single diagnostic it must
   produce, copied out before the arena dies. */
static void expect_one_lex_diag(const char *source, char *message,
                                size_t message_capacity,
                                FreyaSpan *span_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    const FreyaDiag *diag;
    freya_diag_init(&diags);
    freya_lex(arena, source, strlen(source), &diags);
    TEST_ASSERT_EQUAL_UINT(1, (unsigned)diags.items.count);
    diag = (const FreyaDiag *)freya_vec_get(&diags.items, 0);
    snprintf(message, message_capacity, "%s", diag->message);
    *span_out = diag->span;
    freya_arena_free(arena);
}

void test_regression_122_non_ascii_identifier(void) {
    char message[512];
    FreyaSpan span;
    RunResult result;

    /* Mixed ASCII/non-ASCII run: one diagnostic spanning the
       whole identifier (13 bytes from offset 25). */
    expect_one_lex_diag("IMMUTABLE VALUE VARIABLE số_lượng: integer = 3\n", message,
                        sizeof message, &span);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(message, "identifiers are ASCII-only"), message);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(message, "U+1ED1"), message);
    TEST_ASSERT_EQUAL_UINT(25, (unsigned)span.offset);
    TEST_ASSERT_EQUAL_UINT(13, (unsigned)span.length);
    TEST_ASSERT_EQUAL_UINT(1, (unsigned)span.line);
    TEST_ASSERT_EQUAL_UINT(26, (unsigned)span.column);

    /* A purely non-ASCII (CJK) name is one run too. */
    expect_one_lex_diag("IMMUTABLE VALUE VARIABLE 变量: integer = 3\n", message,
                        sizeof message, &span);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(message, "identifiers are ASCII-only"), message);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(message, "U+53D8"), message);
    TEST_ASSERT_EQUAL_UINT(25, (unsigned)span.offset);
    TEST_ASSERT_EQUAL_UINT(6, (unsigned)span.length);

    /* Used twice: two diagnostics total, no parser cascade. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE số_lượng: integer = 3\n"
        "\tprint(số_lượng)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_UINT(
        2, (unsigned)count_occurrences(result.diagnostics,
                                       "error["));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE 变量: integer = 3\n"
        "\tprint(变量)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_UINT(
        2, (unsigned)count_occurrences(result.diagnostics,
                                       "error["));

    /* UTF-8 in strings and comments is ordinary text. */
    result = run_source(
        "/* số lượng */\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"số lượng\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("số lượng\n", result.output);

    /* Invalid UTF-8 is the single E0105, with no per-byte
       E0101 cascade after it. */
    expect_one_lex_diag("IMMUTABLE VALUE VARIABLE \xffx: integer = 3\n",
                        message, sizeof message, &span);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(message, "invalid UTF-8"), message);
}
