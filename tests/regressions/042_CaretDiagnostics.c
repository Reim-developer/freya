#include "../test_util.h"
#include "unity.h"

/* Regression: diagnostics rendered as a bare
   file:line:column header with no source line, caret span,
   label, or help line, and did-you-mean existed only for
   unknown variables. The header stays byte-identical; the
   Rust-style snippet follows it. */
void test_regression_042_caret_diagnostics(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable count: integer = 1\n"
        "\tprint(cuont)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "test.frey:3:8: error[E0301]: unknown variable "
        "'cuont'\n"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "3 |     print(cuont)"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "^^^^^ not found in this scope"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "= help: did you mean 'count'?"));

    /* Unknown types and std functions suggest too. */
    result = run_source(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable q: Ponit = new Point(x: 1)\n"
        "\tprint(builtin::https_gett(\"x\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "unknown type 'Ponit'"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "= help: did you mean 'Point'?"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "import std::https from std as https and call "
        "https::get(...)"));
}
