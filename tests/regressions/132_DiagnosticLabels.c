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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = 1\n"
        "\tprint(x())\n"
        "END FUNCTION main\n");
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
        "FROM std IMPORT fs\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(fs::nosuch())\n"
        "END FUNCTION main\n");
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
    TEST_ASSERT_NULL(strstr(result.diagnostics, "PRIVATE"));

    /* Private module member stays E0701. */
    expect_diag(
        "FROM std IMPORT fs\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(fs::glob_normalize(\"x\"))\n"
        "END FUNCTION main\n",
        "error[E0701]: function 'glob_normalize' is private "
        "in module 'fs'");

    /* No main and main signature. */
    expect_diag(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION helper\n",
        "program has no main function");
    expect_diag(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION helper\n",
        "declare 'PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:'");
    expect_diag(
        "PRIVATE FUNCTION main(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "invalid main signature");
    result = run_source(
        "PRIVATE FUNCTION main(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(n)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "change the annotation"));

    /* otherwise absent in a void function is the panic
       boundary: the runtime error names the absent value. */
    result = run_source(
        "PRIVATE FUNCTION value() RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\tRETURN None\n"
        "END FUNCTION value\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE n: integer = value() OTHERWISE ABSENT\n"
        "\tprint(n)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "unhandled absent value"));

    /* expect is removed: plain unknown-method error, no
       migration hint. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE v: Maybe OF integer = None\n"
        "\tprint(v.expect(\"need a value\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "has no method 'expect'"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "value_or"));

    /* Missing map key names the key. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tprint(m AT \"missing\")\n"
        "END FUNCTION main\n");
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
        "PRIVATE FUNCTION f(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n\n"
        "END FUNCTION f\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(\"x\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "change the argument to the expected type, or "
        "change the parameter type"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "ANNOTATION"));

    /* Duplicate import. */
    expect_diag(
        "FROM std IMPORT fs\n"
        "FROM std IMPORT fs\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "bound twice");
    expect_diag(
        "FROM std IMPORT fs\n"
        "FROM std IMPORT fs\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "give one import a different alias");

    /* Qualified names render in source form. */
    result = run_source(
        "FROM std IMPORT tcp\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: integer = tcp::TcpStream::connect(\"127.0.0.1\", 1)\n"
        "\tprint(s)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "Result OF tcp::TcpStream AND string"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "tcp.TcpStream"));

    /* Did-you-mean once, in the help. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 1\n"
        "\tprint(cuont)\n"
        "END FUNCTION main\n");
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
