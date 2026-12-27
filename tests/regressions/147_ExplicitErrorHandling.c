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
        "private structure Error:\n"
        "\tpublic field message: string\n"
        "end\n"
        "private function load(ok: boolean) returns Result<void, Error>:\n"
        "\tif ok:\n"
        "\t\treturn Success()\n"
        "\tend\n"
        "\treturn Failure(new Error(message: \"nope\"))\n"
        "end\n"
        "private function run(ok: boolean) returns Result<integer, Error>:\n"
        "\tload(ok) otherwise error\n"
        "\treturn Success(42)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(run(true).value_or(-1))\n"
        "\tmatch run(false):\n"
        "\t\tcase Success(value) => print(value)\n"
        "\t\tcase Failure(error):\n"
        "\t\t\tprint(error.message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(match Some(3) { case Some(n) => n, case None => 0 })\n"
        "end\n",
        "42\nnope\n3\n");

    /* Void boundary: Failure becomes a runtime error carrying
       the error value; absent names the absent value. */
    expect_error_after_output(
        "private function main() returns void:\n"
        "\tprint(\"before\")\n"
        "\tvariable n: integer = \"x\".parse_integer() otherwise error\n"
        "\tprint(n)\n"
        "end\n",
        "before\n", "unhandled Failure:");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable none: Option<integer> = None\n"
        "\tvariable n: integer = none otherwise absent\n"
        "\tprint(n)\n"
        "end\n",
        "unhandled absent value");

    /* Option propagation and async propagation. */
    expect_output(
        "private function head(xs: integer[]) returns Option<integer>:\n"
        "\tmutable variable copy: integer[] = xs\n"
        "\tvariable first: integer = copy.pop() otherwise absent\n"
        "\treturn Some(first)\n"
        "end\n"
        "private asynchronous function fetch(ok: boolean) returns Future<Result<integer, string>>:\n"
        "\tif ok:\n"
        "\t\treturn Success(7)\n"
        "\tend\n"
        "\treturn Failure(\"down\")\n"
        "end\n"
        "private asynchronous function load(ok: boolean) returns Future<Result<integer, string>>:\n"
        "\tvariable value: integer = await fetch(ok) otherwise error\n"
        "\treturn Success(value + 1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(head([9]).value_or(-1))\n"
        "\tprint(head([]).value_or(-1))\n"
        "\tprint(block_on(load(true)).value_or(-1))\n"
        "\tprint(block_on(load(false)).is_failure())\n"
        "end\n",
        "9\n-1\n8\ntrue\n");

    /* Wrong error type names both types. */
    expect_error(
        "private function f(value: Result<integer, string>)"
        " returns Result<integer, integer>:\n"
        "\tvariable n: integer = value otherwise error\n"
        "\treturn Success(n)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(Success(1)).value_or(-1))\n"
        "end\n",
        "error type mismatch: operand Result<integer, string> has "
        "error type string, but 'f' returns Result<integer, "
        "integer> with error type integer");

    /* Removed spellings are plain errors, no migration hints. */
    expect_error(
        "private function main() returns void:\n"
        "\tvariable n: integer = \"42\".parse_integer()?\n"
        "\tprint(n)\n"
        "end\n",
        "unexpected '?'");
    expect_error(
        "private function main() returns void:\n"
        "\tprint(Some(1).unwrap())\n"
        "end\n",
        "has no method 'unwrap'");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable good: Result<integer, string> = Success(1)\n"
        "\tprint(good.expect(\"value\"))\n"
        "end\n",
        "has no method 'expect'");
    expect_error(
        "private function main() returns void:\n"
        "\tprint(Ok(1).value_or(0))\n"
        "end\n",
        "Ok");
    expect_error(
        "private function main() returns void:\n"
        "\tmatch Some(1):\n"
        "\t\tSome(n):\n"
        "\t\t\tprint(n)\n"
        "\t\tend\n"
        "\t\tNone:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "a match arm starts with 'case'");

    /* Must-use: discarded statement and unused binding. */
    expect_error(
        "private function main() returns void:\n"
        "\t\"42\".parse_integer()\n"
        "end\n",
        "discarded Result value");
    expect_error(
        "private function main() returns void:\n"
        "\tvariable parsed: Result<integer, string> ="
        " \"42\".parse_integer()\n"
        "\tprint(1)\n"
        "end\n",
        "unused Result binding");

    /* Exhaustiveness is enforced with case arms. */
    expect_error(
        "private function main() returns void:\n"
        "\tprint(match Some(1) { case Some(n) => n })\n"
        "end\n",
        "not exhaustive");

    /* Manual panic path. */
    expect_error_after_output(
        "private function main() returns void:\n"
        "\tvariable bad: Result<integer, string> = Failure(\"boom\")\n"
        "\tmatch bad:\n"
        "\t\tcase Success(value) => print(value)\n"
        "\t\tcase Failure(error) => panic(error)\n"
        "\tend\n"
        "end\n",
        "", "panic: \"boom\"");
}
