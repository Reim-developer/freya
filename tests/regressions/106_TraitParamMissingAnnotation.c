#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "../test_util.h"

/* Regression: a trait method parameter without a type
   annotation is a NULL type in the AST, and trait
   signature validation dereferenced it. show(self) crashed
   in the first-parameter self: Self check itself;
   show(IMMUTABLE VALUE selfdivelf) and show(self: Self, x) crashed when an
   implement's signature comparison substituted the NULL trait
   parameter type (found by the libFuzzer front-end smoke
   mutating examples/classes.frey); and a later untyped
   parameter with no implement was silently accepted. Trait
   parameters now get the function-parameter treatment:
   the first parameter is diagnosed by the self: Self
   check, later parameters are E0408 missing annotations,
   and a placeholder type keeps later phases from
   dereferencing NULL on an already-diagnosed program. */

static void expect_error_contains(const char *source,
                                  const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, source);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
}

void test_regression_106_trait_param_missing_annotation(
    void) {
    /* Untyped self: the self: Self diagnostic, not a crash
       in the check that emits it. */
    expect_error_contains(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must be self: Self");

    /* Misnamed untyped first parameter with an implement: the
       implement signature comparison substitutes trait
       parameter types and must not dereference NULL. */
    expect_error_contains(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE selfdivelf) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE CLASS Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE name: string):\n"
        "\t\tBIND name TO SELF.name\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Counter\n"
        "IMPLEMENT Show FOR Counter:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF.name\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must be self: Self");

    /* A later untyped parameter is a missing annotation,
       with or without an implement to compare against. */
    expect_error_contains(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE x) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "missing type annotation for parameter 'x'");
    expect_error_contains(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE x) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE CLASS Counter:\n"
        "\tPUBLIC CONSTRUCTOR():\n"
        "\t\tDO NOTHING\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Counter\n"
        "IMPLEMENT Show FOR Counter:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Counter, IMMUTABLE VALUE x: string) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN x\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "missing type annotation for parameter 'x'");

    /* The annotated form still checks and runs. */
    {
        RunResult result = run_source(
            "PRIVATE TRAIT Show:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE x: string) RETURNS IMMUTABLE VALUE string\n"
            "END TRAIT Show\n"
            "PRIVATE CLASS Counter:\n"
            "\tPUBLIC CONSTRUCTOR():\n"
            "\t\tDO NOTHING\n"
            "\tEND CONSTRUCTOR\n"
            "END CLASS Counter\n"
            "IMPLEMENT Show FOR Counter:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Counter, IMMUTABLE VALUE x: string) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN x\n"
            "\tEND FUNCTION show\n"
            "END IMPLEMENT Counter\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE counter: Counter = NEW Counter()\n"
            "\tIMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = counter AS SHARED DYNAMIC Show\n"
            "\tprint(shown.show(\"hi\"))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("hi\n", result.output);
    }
}
