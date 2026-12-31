#include "unity.h"
#include "../test_util.h"

/* Regression: the trait implementation keyword is 'implement',
   the trait object type is written 'dynamic Trait', and the
   boolean and character types are 'boolean' and 'character',
   with conversion (n AS character) and the string method
   characters() returning character[]. The old spellings 'impl',
   'dyn', 'bool', and 'char' are plain errors with no migration
   hint and are ordinary identifiers again. On the previous
   surface the rejected programs below ran and the accepted
   program did not parse, so this test fails there. */

static void expect_rejected_plain(const char *source,
                                  const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "did you mean 'implement'"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "did you mean 'dynamic'"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "did you mean 'boolean'"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "did you mean 'character'"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "did you mean 'characters'"));
}

void test_regression_144_full_word_keywords(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD visible: boolean\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT Show FOR Vec:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Vec) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"vec\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Counter, IMMUTABLE VALUE by: boolean) RETURNS IMMUTABLE VALUE boolean:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN by\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Show FOR Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"box\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Box\n"
        "PRIVATE STRUCTURE Countdown:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Countdown\n"
        "IMPLEMENT Iterator OF integer FOR Countdown:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Countdown) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tIF SELF.n LESS THAN OR EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\tEND\n"
        "\t\tBIND SELF.n - 1 TO SELF.n\n"
        "\t\tRETURN Some(SELF.n)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Countdown\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE impl: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE dyn: integer = 2\n"
        "\tIMMUTABLE VALUE VARIABLE bool: integer = 3\n"
        "\tIMMUTABLE VALUE VARIABLE char: integer = 4\n"
        "\tprint(impl + dyn + bool + char)\n"
        "\tIMMUTABLE VALUE VARIABLE v: Vec = NEW Vec(x: 1, visible: TRUE)\n"
        "\tIMMUTABLE VALUE VARIABLE d: SHARED DYNAMIC Show = v AS SHARED DYNAMIC Show\n"
        "\tprint(d.show())\n"
        "\tprint(v.visible)\n"
        "\tMUTABLE VALUE VARIABLE c: Counter = NEW Counter(n: 0)\n"
        "\tprint(c.bump(TRUE))\n"
        "\tIMMUTABLE VALUE VARIABLE b: Box OF integer = NEW Box OF integer(value: 7)\n"
        "\tprint(b.show())\n"
        "\tMUTABLE VALUE VARIABLE it: SHARED DYNAMIC Iterator OF integer = NEW Countdown(n: 2) AS SHARED DYNAMIC Iterator OF integer\n"
        "\tprint(it.next().value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE letter: character = 'a'\n"
        "\tprint(letter)\n"
        "\tprint((98 AS character))\n"
        "\tprint(\"ab\".characters() AT 1)\n"
        "\tFOR IMMUTABLE VALUE x: character IN \"xy\":\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "10\nvec\ntrue\ntrue\nbox\n1\na\nb\nb\nx\ny\n");
    expect_rejected_plain(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE S\n"
        "impl Show FOR IMMUTABLE VALUE S:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: S) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error");
    expect_rejected_plain(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE d: dyn Show = 1\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE b: bool = TRUE\n"
        "\tprint(b)\n"
        "END FUNCTION main\n",
        "unknown type 'bool'");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE c: char = 'a'\n"
        "\tprint(c)\n"
        "END FUNCTION main\n",
        "unknown type 'char'");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(char(98))\n"
        "END FUNCTION main\n",
        "unknown function 'char'");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"ab\".chars() AT 0)\n"
        "END FUNCTION main\n",
        "has no method 'chars'");
    expect_rejected_plain(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: S) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: S) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'Show'");
}
