#include "../test_util.h"
#include "unity.h"

/* Regression: a monomorphized generic iterator method lost its
   is_method flag, so return released self before the VM could write
   the advanced state back to the receiver variable. */
void test_regression_008_generic_iterator_writeback(void) {
    RunResult result = run_source(
        "struct Repeat<T>:\n"
        "\tvalue: T\n"
        "\tremaining: int\n"
        "end\n"
        "impl<T> Iterator<T> for Repeat<T>:\n"
        "\tfunction next(mutable var self: Repeat<T>) -> Option<T>:\n"
        "\t\tif self.remaining <= 0:\n"
        "\t\t\treturn None\n"
        "\t\tend\n"
        "\t\tself.remaining -= 1\n"
        "\t\treturn Some(self.value)\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tmutable var repeat: Repeat<string> = Repeat<string> { value: "
        "\"go\", remaining: 2 }\n"
        "\tfor word: string in repeat:\n"
        "\t\tprint(word)\n"
        "\tend\n"
        "\tprint(repeat.remaining)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("go\ngo\n0\n", result.output);
}
