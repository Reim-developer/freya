#include <stdlib.h>
#include <string.h>

#include "../test_util.h"
#include "freya/checker.h"
#include "freya/lexer.h"
#include "freya/loader.h"
#include "unity.h"

/* Regression: only parser diagnostics were capped (32 plus
   a note). Lexer and checker diagnostics were unbounded:
   5000 '#' characters produced 5000 diagnostics and about
   2 MB of stderr, and 500 unknown variables produced 500.
   The documentation promised a cap with a note. Every
   diagnostic now passes one shared budget in the diagnostic
   list: 32 errors and 32 warnings are reported, further
   diagnostics of that severity are counted and named by one
   summary diagnostic, and has-errors/has-warnings still see
   the suppressed ones, so exit codes do not change. A flood
   of warnings cannot suppress a later error, which is what
   keeps a runtime error after 32 warnings visible. */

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

static const FreyaDiag *diag_at(const FreyaDiagList *diags,
                                size_t index) {
    return (const FreyaDiag *)freya_vec_get(&diags->items, index);
}

/* Loads and checks source into a fresh diagnostic list. The
   arena outlives the assertions; the caller frees it. */
static FreyaArena *check_source(const char *source,
                                FreyaDiagList *diags) {
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    freya_diag_init(diags);
    if (freya_load_program_source(arena, "TEST.frey", source,
                                  strlen(source), &program,
                                  diags) == 0) {
        freya_check(arena, &program, diags);
    }
    return arena;
}

void test_regression_123_diagnostic_cap(void) {
    FreyaArena *arena;
    FreyaDiagList diags;
    char *source;
    const FreyaDiag *summary;

    /* Lexer flood: 32 reported, one summary naming the
       4968 suppressed. */
    source = repeat_join("", "#", 5000, "\n");
    arena = freya_arena_new();
    freya_diag_init(&diags);
    freya_lex(arena, source, strlen(source), &diags);
    TEST_ASSERT_EQUAL_UINT(33, (unsigned)diags.items.count);
    summary = diag_at(&diags, 32);
    TEST_ASSERT_EQUAL_STRING("E0206", summary->code_name);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(summary->message, "4968"), summary->message);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(summary->message, "suppressed"), summary->message);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
    free(source);

    /* Checker flood: 500 unknown variables, 32 reported and
       468 suppressed. */
    source = repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n",
        "\tprint(unknown_variable_xyz)\n", 500, "END FUNCTION main\n");
    arena = check_source(source, &diags);
    TEST_ASSERT_EQUAL_UINT(33, (unsigned)diags.items.count);
    summary = diag_at(&diags, 32);
    TEST_ASSERT_EQUAL_STRING("E0206", summary->code_name);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(summary->message, "468"), summary->message);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
    free(source);

    /* Parser flood: same bound, summary included. The exact
       suppressed count is the parser's recovery business;
       the bound and the note are the contract. */
    source = repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n",
        "\tIMMUTABLE VALUE VARIABLE x: integer = = 3\n", 200, "END FUNCTION main\n");
    arena = check_source(source, &diags);
    TEST_ASSERT_EQUAL_UINT(33, (unsigned)diags.items.count);
    summary = diag_at(&diags, 32);
    TEST_ASSERT_EQUAL_STRING("E0206", summary->code_name);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(summary->message, "suppressed"), summary->message);
    freya_arena_free(arena);
    free(source);

    /* Under the cap nothing changes: every diagnostic is
       reported and there is no summary. */
    arena = check_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(first_unknown)\n"
        "\tprint(second_unknown)\n"
        "\tprint(third_unknown)\n"
        "END FUNCTION main\n",
        &diags);
    TEST_ASSERT_EQUAL_UINT(3, (unsigned)diags.items.count);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);

    /* Warnings have their own budget: 40 discarded
       must_use() results cap at 32 plus a warning summary,
       and the error after them is still reported. The
       annotated function returns a plain integer: a
       discarded Result is the must-use error instead. */
    source = repeat_join(
        "ANNOTATIONS\n"
        "\tmust_use()\n"
        "END\n"
        "PRIVATE FUNCTION counted() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION counted\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n",
        "\tcounted()\n", 40,
        "\tprint(unknown_variable_xyz)\n"
        "END FUNCTION main\n");
    arena = check_source(source, &diags);
    /* 32 warnings + warning summary + 1 error. */
    TEST_ASSERT_EQUAL_UINT(34, (unsigned)diags.items.count);
    summary = diag_at(&diags, 32);
    TEST_ASSERT_EQUAL_STRING("W2004", summary->code_name);
    TEST_ASSERT_TRUE(summary->is_warning);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(summary->message, "8 further"), summary->message);
    TEST_ASSERT_EQUAL_STRING("E0301",
                             diag_at(&diags, 33)->code_name);
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    TEST_ASSERT_TRUE(freya_diag_has_warnings(&diags));
    freya_arena_free(arena);
    free(source);
}
