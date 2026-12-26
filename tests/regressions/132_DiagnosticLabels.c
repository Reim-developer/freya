#include "../test_util.h"
#include "unity.h"

/* Regression: catalog-default label/help was wrong
   systematically. Calling an integer variable reported
   E0302 unknown function with itself as the did-you-mean;
   an unknown module member reported E0701 private with
   declare-it-public help; no-main, main signature,
   ?-in-void, expect, missing map key, argument mismatch,
   and duplicate import all carried generic or wrong
   label/help; qualified struct names leaked the internal
   dot join (tcp.TcpStream); and did-you-mean repeated in
   headline and help. Each case pins code, label, and
   help, and the absence of the wrong text. */
static void expect_diag(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics,
                                        needle),
                                 result.diagnostics);
}

void test_regression_132_diagnostic_labels(void) {
    RunResult result;

    /* Not callable: E0503, no self-suggestion. */
    result = run_source(
        "private function main() -> void:\n"
        "\tvariable x: integer = 1\n"
        "\tprint(x())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "error[E0503]: cannot call a value of type integer"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "not callable"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "did you mean"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "unknown function"));

    /* Unknown module member: E0903, spelling help. */
    result = run_source(
        "import std::fs from std as fs\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(fs::nosuch())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "error[E0903]: module 'fs' has no function or "
        "constant 'nosuch'"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "no such declaration in this module"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "check the spelling against the public "
        "declarations of module 'fs'"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "private"));

    /* Private module member stays E0701. */
    expect_diag(
        "import std::fs from std as fs\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(fs::glob_normalize(\"x\"))\n"
        "end\n",
        "error[E0701]: function 'glob_normalize' is private "
        "in module 'fs'");

    /* No main and main signature. */
    expect_diag(
        "private function helper() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "missing entry point");
    expect_diag(
        "private function helper() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "declare 'private function main() -> void:'");
    expect_diag(
        "private function main(n: integer) -> void:\n"
        "\tprint(n)\n"
        "end\n",
        "invalid main signature");
    result = run_source(
        "private function main(n: integer) -> void:\n"
        "\tprint(n)\n"
        "end\n");
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "change the annotation"));

    /* ? in a void function. */
    expect_diag(
        "private function value() -> Option<integer>:\n"
        "\treturn None\n"
        "end\n"
        "\n"
        "private function main() -> void:\n"
        "\tvariable n: integer = value()?\n"
        "\tprint(n)\n"
        "end\n",
        "cannot propagate None here");
    expect_diag(
        "private function value() -> Option<integer>:\n"
        "\treturn None\n"
        "end\n"
        "\n"
        "private function main() -> void:\n"
        "\tvariable n: integer = value()?\n"
        "\tprint(n)\n"
        "end\n",
        "handle the None case with match, unwrap_or, or "
        "expect instead of ?");

    /* expect on None: user headline, expect label/help. */
    result = run_source(
        "private function main() -> void:\n"
        "\tvariable v: Option<integer> = None\n"
        "\tprint(v.expect(\"need a value\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "error[E1003]: need a value"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "expect called on None"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "assertion failed"));
    TEST_ASSERT_NULL(strstr(result.diagnostics,
                            "asserted condition"));

    /* Missing map key names the key. */
    result = run_source(
        "private function main() -> void:\n"
        "\tvariable m: Map<string, integer> = "
        "Map<string, integer> { \"a\": 1 }\n"
        "\tprint(m[\"missing\"])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "error[E1002]: map key \"missing\" is not present"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "key not in map"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "out of bounds"));
    TEST_ASSERT_NULL(strstr(result.diagnostics,
                            "check the index against the "
                            "length"));

    /* Argument mismatch help mentions no annotation. */
    result = run_source(
        "private function f(n: integer) -> integer:\n"
        "\treturn n\n"
        "end\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(f(\"x\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "change the argument to the expected type, or "
        "change the parameter type"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "annotation"));

    /* Duplicate import. */
    expect_diag(
        "import std::fs from std as fs\n"
        "import std::fs from std as fs\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "duplicate import");
    expect_diag(
        "import std::fs from std as fs\n"
        "import std::fs from std as fs\n"
        "\n"
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n",
        "remove one of the duplicate imports");

    /* Qualified names render in source form. */
    result = run_source(
        "import std::tcp from std as tcp\n"
        "\n"
        "private function main() -> void:\n"
        "\tvariable s: integer = "
        "tcp::TcpStream::connect(\"127.0.0.1\", 1)\n"
        "\tprint(s)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "Result<tcp::TcpStream, string>"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "tcp.TcpStream"));

    /* Did-you-mean once, in the help. */
    result = run_source(
        "private function main() -> void:\n"
        "\tmutable variable count: integer = 1\n"
        "\tprint(cuont)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "error[E0301]: unknown variable 'cuont'\n"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= help: did you mean 'count'?"));
    TEST_ASSERT_NULL(strstr(
        result.diagnostics,
        "unknown variable 'cuont'; did you mean"));
}
