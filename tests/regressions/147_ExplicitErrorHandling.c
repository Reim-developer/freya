#include "../test_util.h"
#include "unity.h"

/* Regression: the explicit error-handling overhaul. Result
   variants are Success and Failure, propagation is spelled
   otherwise error / otherwise absent at lowest precedence,
   match arms start with case in both registers, unwrap and
   expect are gone, and a discarded or unused Result value is
   a compile error. Error stays a free type name. */

void test_regression_147_explicit_error_handling(void) {
    /* Success and failure propagation, statement discard,
       void success, and a user-defined Error type. */
    expect_output(
        "PRIVATE STRUCTURE Error:\n"
        "\tPUBLIC FIELD message: string\n"
        "END STRUCTURE Error\n"
        "PRIVATE FUNCTION load(ok: boolean) RETURNS Result OF void AND Error:\n"
        "\tIF ok:\n"
        "\t\tRETURN Success()\n"
        "\tEND\n"
        "\tRETURN Failure(NEW Error(message: \"nope\"))\n"
        "END FUNCTION load\n"
        "PRIVATE FUNCTION run(ok: boolean) RETURNS Result OF integer AND Error:\n"
        "\tload(ok) OTHERWISE ERROR\n"
        "\tRETURN Success(42)\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(run(TRUE).value_or(-1))\n"
        "\tMATCH run(FALSE):\n"
        "\t\tCASE Success(value) THEN print(value)\n"
        "\t\tCASE Failure(error):\n"
        "\t\t\tprint(error.message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(MATCH Some(3) { CASE Some(n) THEN n, CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        "42\nnope\n3\n");

    /* Void boundary: Failure becomes a runtime error carrying
       the error value; absent names the absent value. */
    expect_error_after_output(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(\"before\")\n"
        "\tVARIABLE n: integer = \"x\".parse_integer() OTHERWISE ERROR\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "before\n", "unhandled Failure:");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE none: Maybe OF integer = None\n"
        "\tVARIABLE n: integer = none OTHERWISE ABSENT\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "unhandled absent value");

    /* Maybe propagation and async propagation. */
    expect_output(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION head(xs: ARRAY OF integer) RETURNS Maybe OF integer:\n"
        "\tMUTABLE VARIABLE copy: ARRAY OF integer = xs\n"
        "\tVARIABLE first: integer = copy.pop() OTHERWISE ABSENT\n"
        "\tRETURN Some(first)\n"
        "END FUNCTION head\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch(ok: boolean) RETURNS Future OF (Result OF integer AND string):\n"
        "\tIF ok:\n"
        "\t\tRETURN Success(7)\n"
        "\tEND\n"
        "\tRETURN Failure(\"down\")\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION load(ok: boolean) RETURNS Future OF (Result OF integer AND string):\n"
        "\tVARIABLE value: integer = AWAIT fetch(ok) OTHERWISE ERROR\n"
        "\tRETURN Success(value + 1)\n"
        "END FUNCTION load\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(head(ARRAY 9 END).value_or(-1))\n"
        "\tprint(head(ARRAY END).value_or(-1))\n"
        "\tprint(block_on_task(load(TRUE)).value_or(-1))\n"
        "\tprint(block_on_task(load(FALSE)).is_failure())\n"
        "END FUNCTION main\n",
        "9\n-1\n8\ntrue\n");

    /* Wrong error type names both types. */
    expect_error(
        "PRIVATE FUNCTION f(value: Result OF integer AND string) RETURNS Result OF integer AND integer:\n"
        "\tVARIABLE n: integer = value OTHERWISE ERROR\n"
        "\tRETURN Success(n)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(Success(1)).value_or(-1))\n"
        "END FUNCTION main\n",
        "error type mismatch: operand Result OF integer AND string has "
        "error type string, but 'f' returns Result OF integer AND "
        "integer with error type integer");

    /* Removed spellings are plain errors, no migration hints. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE n: integer = \"42\".parse_integer()?\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "unexpected '?'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(Some(1).unwrap())\n"
        "END FUNCTION main\n",
        "has no method 'unwrap'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE good: Result OF integer AND string = Success(1)\n"
        "\tprint(good.expect(\"value\"))\n"
        "END FUNCTION main\n",
        "has no method 'expect'");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(Ok(1).value_or(0))\n"
        "END FUNCTION main\n",
        "Ok");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMATCH Some(1):\n"
        "\t\tSome(n):\n"
        "\t\t\tprint(n)\n"
        "\t\tEND\n"
        "\t\tNone:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND FUNCTION main\n"
        "\tEND\n"
        "END\n",
        "a match arm starts with 'CASE'");

    /* Must-use: discarded statement and unused binding. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\t\"42\".parse_integer()\n"
        "END FUNCTION main\n",
        "discarded Result value");
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE parsed: Result OF integer AND string = \"42\".parse_integer()\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unused Result binding");

    /* Exhaustiveness is enforced with case arms. */
    expect_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(MATCH Some(1) { CASE Some(n) THEN n })\n"
        "END FUNCTION main\n",
        "not exhaustive");

    /* Manual panic path. */
    expect_error_after_output(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE bad: Result OF integer AND string = Failure(\"boom\")\n"
        "\tMATCH bad:\n"
        "\t\tCASE Success(value) THEN print(value)\n"
        "\t\tCASE Failure(error) THEN panic(error)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "", "panic: \"boom\"");
}
