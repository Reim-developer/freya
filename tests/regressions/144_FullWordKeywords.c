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
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD visible: boolean\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT Show FOR Vec:\n"
        "\tPUBLIC FUNCTION show(SELF: Vec) RETURNS string:\n"
        "\t\tRETURN \"vec\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VARIABLE SELF: Counter, by: boolean) RETURNS boolean:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN by\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Show FOR Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(SELF: Box OF T) RETURNS string:\n"
        "\t\tRETURN \"box\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Box\n"
        "PRIVATE STRUCTURE Countdown:\n"
        "\tPUBLIC FIELD n: integer\n"
        "END STRUCTURE Countdown\n"
        "IMPLEMENT Iterator OF integer FOR Countdown:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VARIABLE SELF: Countdown) RETURNS Maybe OF integer:\n"
        "\t\tIF SELF.n LESS THAN OR EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\tEND\n"
        "\t\tBIND SELF.n - 1 TO SELF.n\n"
        "\t\tRETURN Some(SELF.n)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Countdown\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE impl: integer = 1\n"
        "\tVARIABLE dyn: integer = 2\n"
        "\tVARIABLE bool: integer = 3\n"
        "\tVARIABLE char: integer = 4\n"
        "\tprint(impl + dyn + bool + char)\n"
        "\tVARIABLE v: Vec = NEW Vec(x: 1, visible: TRUE)\n"
        "\tVARIABLE d: DYNAMIC Show = v\n"
        "\tprint(d.show())\n"
        "\tprint(v.visible)\n"
        "\tMUTABLE VARIABLE c: Counter = NEW Counter(n: 0)\n"
        "\tprint(c.bump(TRUE))\n"
        "\tVARIABLE b: Box OF integer = NEW Box OF integer(value: 7)\n"
        "\tprint(b.show())\n"
        "\tMUTABLE VARIABLE it: DYNAMIC Iterator OF integer = NEW Countdown(n: 2)\n"
        "\tprint(it.next().value_or(0))\n"
        "\tVARIABLE letter: character = 'a'\n"
        "\tprint(letter)\n"
        "\tprint((98 AS character))\n"
        "\tprint(\"ab\".characters() AT 1)\n"
        "\tFOR x: character IN \"xy\":\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "10\nvec\ntrue\ntrue\nbox\n1\na\nb\nb\nx\ny\n");
    expect_rejected_plain(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "impl Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error");
    expect_rejected_plain(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE d: dyn Show = 1\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "error");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE b: bool = TRUE\n"
        "\tprint(b)\n"
        "END FUNCTION main\n",
        "unknown type 'bool'");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE c: char = 'a'\n"
        "\tprint(c)\n"
        "END FUNCTION main\n",
        "unknown type 'char'");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(char(98))\n"
        "END FUNCTION main\n",
        "unknown function 'char'");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(\"ab\".chars() AT 0)\n"
        "END FUNCTION main\n",
        "has no method 'chars'");
    expect_rejected_plain(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "IMPLEMENT Show FOR S:\n"
        "\tPUBLIC FUNCTION show(SELF: S) RETURNS string:\n"
        "\t\tRETURN \"s\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT S\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'Show'");
}
