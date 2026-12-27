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
   show(selfdivelf) and show(self: Self, x) crashed when an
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
        "private trait Show:\n"
        "\tpublic function show(self) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "must be self: Self");

    /* Misnamed untyped first parameter with an implement: the
       implement signature comparison substitutes trait
       parameter types and must not dereference NULL. */
    expect_error_contains(
        "private trait Show:\n"
        "\tpublic function show(selfdivelf) returns string\n"
        "end\n"
        "private class Counter:\n"
        "\tpublic field name: string\n"
        "\tpublic constructor(name: string):\n"
        "\t\tself.name = name\n"
        "\tend\n"
        "end\n"
        "implement Show for Counter:\n"
        "\tpublic function show(self: Counter) returns string:\n"
        "\t\treturn self.name\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "must be self: Self");

    /* A later untyped parameter is a missing annotation,
       with or without an implement to compare against. */
    expect_error_contains(
        "private trait Show:\n"
        "\tpublic function show(self: Self, x) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "missing type annotation for parameter 'x'");
    expect_error_contains(
        "private trait Show:\n"
        "\tpublic function show(self: Self, x) returns string\n"
        "end\n"
        "private class Counter:\n"
        "\tpublic constructor():\n"
        "\tend\n"
        "end\n"
        "implement Show for Counter:\n"
        "\tpublic function show(self: Counter, "
        "x: string) returns string:\n"
        "\t\treturn x\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "missing type annotation for parameter 'x'");

    /* The annotated form still checks and runs. */
    {
        RunResult result = run_source(
            "private trait Show:\n"
            "\tpublic function show(self: Self, x: string) "
            "returns string\n"
            "end\n"
            "private class Counter:\n"
            "\tpublic constructor():\n"
            "\tend\n"
            "end\n"
            "implement Show for Counter:\n"
            "\tpublic function show(self: Counter, "
            "x: string) returns string:\n"
            "\t\treturn x\n"
            "\tend\n"
            "end\n"
            "private function main() returns void:\n"
            "\tvariable counter: Counter = new Counter()\n"
            "\tvariable shown: dynamic Show = counter\n"
            "\tprint(shown.show(\"hi\"))\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("hi\n", result.output);
    }
}
