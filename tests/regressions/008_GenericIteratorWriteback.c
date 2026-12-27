#include "../test_util.h"
#include "unity.h"

/* Regression: a monomorphized generic iterator method lost its
   is_method flag, so return released self before the VM could write
   the advanced state back to the receiver variable. */
void test_regression_008_generic_iterator_writeback(void) {
    RunResult result = run_source(
        "import std::typing from std as typing\n" "private generic structure Repeat where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "\tpublic field remaining: integer\n"
        "end\n"
        "generic implement Iterator<T> for Repeat<T> where T: typing::AnyType:\n"
        "\tpublic function next(mutable variable self: Repeat<T>) returns Option<T>:\n"
        "\t\tif self.remaining <= 0:\n"
        "\t\t\treturn None\n"
        "\t\tend\n"
        "\t\tself.remaining -= 1\n"
        "\t\treturn Some(self.value)\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable repeat: Repeat<string> = new Repeat<string>( value: "
        "\"go\", remaining: 2 )\n"
        "\tfor word: string in repeat:\n"
        "\t\tprint(word)\n"
        "\tend\n"
        "\tprint(repeat.remaining)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("go\ngo\n0\n", result.output);
}
