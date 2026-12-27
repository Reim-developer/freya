#include "unity.h"
#include "../test_util.h"

/* Regression: keywords are full words in uppercase and the
   operators that compare, bind, index, or construct are
   words. BIND replaces assignment, comparisons are EQUAL /
   NOT EQUAL / GREATER THAN / LESS THAN with OR EQUAL forms,
   reference identity is IDENTICAL TO, match arms use CASE
   pattern THEN expression, arrays are ARRAY OF T, ARRAY
   values END, and values AT index, and generic arguments
   use OF with AND or TO connectors, and a nested generic
   argument is parenthesized so OF never chains flat. The
   symbolic and
   lowercase spellings are plain errors with no migration
   hint. On the previous surface the accepted program did
   not parse and the rejected programs ran. */

static void expect_rejected_plain(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["),
        result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_169_uppercase_word_operators(void) {
    expect_output(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC FIELD count: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE values: ARRAY OF integer = ARRAY 1, 3, 5 END\n"
        "\tBIND 9 TO values AT 1\n"
        "\tMUTABLE VARIABLE total: integer = 0\n"
        "\tBIND total + (values AT 1) TO total\n"
        "\tprint(total)\n"
        "\tprint(identity OF integer(7))\n"
        "\tVARIABLE boxed: Box OF integer = NEW Box OF integer(value: 8)\n"
        "\tprint(boxed.value)\n"
        "\tprint(MATCH total { CASE 9 THEN \"nine\", CASE _ THEN \"other\" })\n"
        "\tprint(1 LESS THAN 2 AND 2 LESS THAN OR EQUAL 2 AND 3 GREATER THAN 2 AND 3 GREATER THAN OR EQUAL 3 AND 1 EQUAL 1 AND 1 NOT EQUAL 2)\n"
        "\tprint(8 >> 1)\n"
        "\tVARIABLE nested: Maybe OF (Result OF integer AND string) = Some(Success(4))\n"
        "\tprint(nested.value_or(Success(0)).value_or(0))\n"
        "\tVARIABLE table: Map OF string TO (ARRAY OF integer) = Map OF string TO (ARRAY OF integer) { \"a\": ARRAY 2 END }\n"
        "\tVARIABLE row: ARRAY OF integer = table.get(\"a\") OTHERWISE ABSENT\n"
        "\tprint(row AT 0)\n"
        "\tVARIABLE empty: ARRAY OF integer = ARRAY END\n"
        "\tprint(len(empty) + len(values AT 1..))\n"
        "\tVARIABLE greeting: string = \"abc\"\n"
        "\tprint(greeting AT 1)\n"
        "\tVARIABLE add_one: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + 1\n"
        "\tprint(add_one(41))\n"
        "END FUNCTION main\n",
        "9\n7\n8\nnine\ntrue\n4\n4\n2\n2\nb\n42\n");

    /* Reference identity is IDENTICAL TO; EQUAL stays value
       comparison. */
    expect_output(
        "PRIVATE CLASS Counter:\n"
        "\tPUBLIC FIELD count: integer\n"
        "\tPUBLIC CONSTRUCTOR(count: integer)\n"
        "END CLASS Counter\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE counter: Counter = NEW Counter(count: 1)\n"
        "\tMUTABLE REFERENCE VARIABLE alias: Counter = counter\n"
        "\tMUTABLE VARIABLE copy: Counter = NEW Counter(count: 1)\n"
        "\tprint(alias IDENTICAL TO counter)\n"
        "\tprint(alias NOT IDENTICAL TO copy)\n"
        "\tBIND alias.count + 1 TO alias.count\n"
        "\tprint(counter.count)\n"
        "END FUNCTION main\n",
        "true\ntrue\n2\n");

    /* Lowercase and mixed-case keywords are plain errors. */
    expect_rejected_plain(
        "private FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tvariable x: integer = 1\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE x: integer = 1\n"
        "\tIF x EQUAL 1:\n"
        "\t\tprint(x)\n"
        "\tEnd\n"
        "END\n");

    /* Assignment and compound assignment are gone; the
       declaration initializer keeps its equals sign. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE x: integer = 1\n"
        "\tx = 2\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE x: integer = 1\n"
        "\tx += 2\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE x: integer = 1\n"
        "\tx++\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");

    /* Symbolic comparisons are gone. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1 == 1)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1 != 2)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1 < 2)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(2 > 1)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1 <= 2)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(2 >= 1)\n"
        "END FUNCTION main\n");

    /* The fat arrow, brackets, and angle brackets are gone. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(MATCH 1 { CASE 1 => 2, CASE _ => 3 })\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE xs: ARRAY OF integer = [1, 2]\n"
        "\tprint(len(xs))\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE xs: integer[] = ARRAY 1 END\n"
        "\tprint(len(xs))\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tprint(xs[0])\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE maybe: Maybe<integer> = Some(1)\n"
        "\tprint(maybe.value_or(0))\n"
        "END FUNCTION main\n");

    /* A reserved uppercase keyword cannot name a binding. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE BIND: integer = 1\n"
        "\tprint(BIND)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE ARRAY: integer = 1\n"
        "\tprint(ARRAY)\n"
        "END\n");

    /* A flat OF chain is ambiguous and rejected; the nested
       generic argument is parenthesized. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE nested: Maybe OF Result OF string AND string = Some(Success(\"x\"))\n"
        "\tprint(nested.is_some())\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE table: Map OF string TO ARRAY OF integer = Map OF string TO (ARRAY OF integer) {}\n"
        "\tprint(len(table))\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE rows: ARRAY OF ARRAY OF integer = ARRAY END\n"
        "\tprint(len(rows))\n"
        "END FUNCTION main\n");
    expect_output(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE rows: ARRAY OF (Maybe OF (Result OF string AND string)) = ARRAY Some(Success(\"x\")) END\n"
        "\tprint(len(rows))\n"
        "END FUNCTION main\n",
        "1\n");
}
