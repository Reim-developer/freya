#include "unity.h"
#include "../test_util.h"

/* Regression: polling an async function whose body compiled to
   native code called the generated entry without the UBSan
   function-sanitizer opt-out that vm.c and vm_generator.c carry.
   Generated code has no type-hash descriptor before its entry,
   so under Clang UBSan the check read eight bytes before the
   JIT mapping and segfaulted. The differential case below runs
   the async body natively at threshold one. */
void test_regression_028_async_jit_sanitizer_entry(void) {
    const char *source =
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function step(x: integer) returns Future<integer>:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..x:\n"
        "\t\ttotal += i\n"
        "\t\tif i % 3 == 0:\n"
        "\t\t\tawait asynchronous::yield_now()\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(step(10)))\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult plain = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("45\n", jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
}
