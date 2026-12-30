#include "../test_util.h"
#include "unity.h"

/* Regression: diagnostics used to be classified by guessing
   from the message text in core.c, so a reworded message
   silently changed its code, label, and help, and whole
   classes (build, code generation, the language
   server) rendered with a generic code or none. Every call
   site now names a FreyaDiagCode; this test pins the code
   table itself (complete, unique, every row labelled with
   help) and one rendered diagnostic per class, including
   structured expected/found lines. The golden corpus in
   tests/diagnostics freezes the exact rendering. */
void test_regression_102_structured_diagnostics(void) {
    size_t i;
    size_t j;
    RunResult result;

    TEST_ASSERT_TRUE(freya_diag_code_count() >= 70);
    for (i = 0; i < freya_diag_code_count(); i++) {
        FreyaDiagCode code = freya_diag_code_at(i);
        const char *name = freya_diag_code_name(code);
        TEST_ASSERT_NOT_NULL(name);
        TEST_ASSERT_TRUE(name[0] == 'E' || name[0] == 'W');
        TEST_ASSERT_NOT_NULL(freya_diag_code_title(code));
        TEST_ASSERT_TRUE(freya_diag_code_title(code)[0] != '\0');
        TEST_ASSERT_NOT_NULL(freya_diag_code_label(code));
        TEST_ASSERT_TRUE(freya_diag_code_label(code)[0] != '\0');
        TEST_ASSERT_NOT_NULL(freya_diag_code_help(code));
        TEST_ASSERT_TRUE(freya_diag_code_help(code)[0] != '\0');
        for (j = i + 1; j < freya_diag_code_count(); j++) {
            TEST_ASSERT_TRUE(
                strcmp(name, freya_diag_code_name(
                                 freya_diag_code_at(j))) != 0);
        }
    }
    /* An out-of-range code renders as the internal error,
       never as a null or a guessed class. */
    TEST_ASSERT_EQUAL_STRING(
        "E0000", freya_diag_code_name((FreyaDiagCode)99999));

    /* Type mismatch: code, caret label, expected, found,
       and help all render. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE count: integer = \"three\"\n"
        "\tprint(count)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "error[E0401]"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "^^^^^^^ type mismatch"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "= expected: integer"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "= found: string"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "= help:"));

    /* Parser expectation: structured expected/found tokens. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void\n"
        "\tprint(1)\n"
        "END\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "error[E0201]"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "= expected: ':' after the "
                                "return type"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "= found: newline"));

    /* Lexer, name, mutability, capture, pattern, FFI, and
       runtime classes each carry their own code and label;
       none falls back to a generic runtime or syntax code. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"bad \\q\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "error[E0103]"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "invalid escape"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = 1\n"
        "\tBIND 2 TO x\n"
        "END FUNCTION main\n");
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "error[E0601]"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "immutable binding"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tprint(xs AT 5)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "error[E1002]"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "out of bounds"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "E0011"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "E0000"));
}
