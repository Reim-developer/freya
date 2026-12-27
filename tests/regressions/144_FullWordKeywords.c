#include "unity.h"
#include "../test_util.h"

/* Regression: the trait implementation keyword is 'implement',
   the trait object type is written 'dynamic Trait', and the
   boolean and character types are 'boolean' and 'character',
   with conversion character(n) and the string method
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
        "import std::typing from std as typing\n" "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure Vec:\n"
        "\tpublic field x: integer\n"
        "\tpublic field visible: boolean\n"
        "end\n"
        "implement Show for Vec:\n"
        "\tpublic function show(self: Vec) returns string:\n"
        "\t\treturn \"vec\"\n"
        "\tend\n"
        "end\n"
        "private structure Counter:\n"
        "\tpublic field n: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function bump(mutable variable self: Counter,"
        " by: boolean) returns boolean:\n"
        "\t\tself.n += 1\n"
        "\t\treturn by\n"
        "\tend\n"
        "end\n"
        "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "generic implement Show for Box<T> where T: typing::AnyType:\n"
        "\tpublic function show(self: Box<T>) returns string:\n"
        "\t\treturn \"box\"\n"
        "\tend\n"
        "end\n"
        "private structure Countdown:\n"
        "\tpublic field n: integer\n"
        "end\n"
        "implement Iterator<integer> for Countdown:\n"
        "\tpublic function next(mutable variable self: Countdown)"
        " returns Option<integer>:\n"
        "\t\tif self.n <= 0:\n"
        "\t\t\treturn None\n"
        "\t\tend\n"
        "\t\tself.n -= 1\n"
        "\t\treturn Some(self.n)\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable impl: integer = 1\n"
        "\tvariable dyn: integer = 2\n"
        "\tvariable bool: integer = 3\n"
        "\tvariable char: integer = 4\n"
        "\tprint(impl + dyn + bool + char)\n"
        "\tvariable v: Vec = new Vec(x: 1, visible: true)\n"
        "\tvariable d: dynamic Show = v\n"
        "\tprint(d.show())\n"
        "\tprint(v.visible)\n"
        "\tmutable variable c: Counter = new Counter(n: 0)\n"
        "\tprint(c.bump(true))\n"
        "\tvariable b: Box<integer> = new Box<integer>(value: 7)\n"
        "\tprint(b.show())\n"
        "\tmutable variable it: dynamic Iterator<integer> ="
        " new Countdown(n: 2)\n"
        "\tprint(it.next().value_or(0))\n"
        "\tvariable letter: character = 'a'\n"
        "\tprint(letter)\n"
        "\tprint(character(98))\n"
        "\tprint(\"ab\".characters()[1])\n"
        "\tfor x: character in \"xy\":\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "end\n",
        "10\nvec\ntrue\ntrue\nbox\n1\na\nb\nb\nx\ny\n");
    expect_rejected_plain(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "impl Show for S:\n"
        "\tpublic function show(self: S) returns string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "error");
    expect_rejected_plain(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable d: dyn Show = 1\n"
        "\tprint(1)\n"
        "end\n",
        "error");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvariable b: bool = true\n"
        "\tprint(b)\n"
        "end\n",
        "unknown type 'bool'");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvariable c: char = 'a'\n"
        "\tprint(c)\n"
        "end\n",
        "unknown type 'char'");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tprint(char(98))\n"
        "end\n",
        "unknown function 'char'");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tprint(\"ab\".chars()[0])\n"
        "end\n",
        "has no method 'chars'");
    expect_rejected_plain(
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure S:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic function show(self: S) returns string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "implement Show for S:\n"
        "\tpublic function show(self: S) returns string:\n"
        "\t\treturn \"s\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "duplicate implement of trait 'Show'");
}
