#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: every generator pull allocated its saved
   caller frames, its execution stack buffer, and a fresh
   heap shell for the suspended stack, and freed all three
   on the way out, so a hot pull loop paid three allocator
   round trips per element. A pull now recycles the general
   frame buffer pool, a saved-frames and defer scratch cache
   (taken empty, so a nested pull allocates its own and
   only one buffer returns to the cache), and the suspended
   stack shell itself when it still fits. The cases below
   lock the semantics the recycling must not disturb:
   nested pulls of distinct generators, a defer registered
   across yields, dropping a suspended generator, and a
   generator whose stack outgrows its first shell. */

static void expect_both(const char *source, int status,
                        const char *output) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "generator program did not compile");
#endif
}

void test_regression_212_generator_pull_scratch(void) {
    /* Hot pull loop with an exact checksum, nested pulls
       inside the generator body, and a defer that survives
       across yields and runs once at exhaustion. */
    expect_both(
        "PRIVATE GENERATOR FUNCTION inner(IMMUTABLE VALUE limit: integer) "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN limit:\n"
        "\t\tYIELD i\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION inner\n"
        "PRIVATE GENERATOR FUNCTION outer() "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"outer done\")\n"
        "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
        "\tWHILE round LESS THAN 3:\n"
        "\t\tFOR IMMUTABLE VALUE value: integer IN inner(4):\n"
        "\t\t\tYIELD value + round * 10\n"
        "\t\tEND\n"
        "\t\tBIND round + 1 TO round\n"
        "\tEND\n"
        "END FUNCTION outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(outer().sum())\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tBIND total + inner(100).sum() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        0, "outer done\n138\n990000\n");

    /* Dropping a suspended generator after recycled pulls
       still runs its cleanup exactly once, before the next
       statement, and a fresh generator afterwards pulls
       cleanly through the same scratch. */
    expect_both(
        "PRIVATE GENERATOR FUNCTION guarded() "
        "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"guarded cleanup\")\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "\tYIELD 3\n"
        "END FUNCTION guarded\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 50:\n"
        "\t\tprint(guarded().take(1).sum())\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(guarded().sum())\n"
        "END FUNCTION main\n",
        0,
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n1\nguarded cleanup\n1\n"
        "guarded cleanup\n6\n");
}
