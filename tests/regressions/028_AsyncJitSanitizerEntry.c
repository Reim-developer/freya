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
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION step(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..x:\n"
        "\t\tBIND total + i TO total\n"
        "\t\tIF i % 3 EQUAL 0:\n"
        "\t\t\tAWAIT asynchronous::yield_now()\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION step\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(step(10)))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult plain = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("45\n", jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
}
