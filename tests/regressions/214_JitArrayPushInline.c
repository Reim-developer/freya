#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: array push took the general core-method
   helper on every trip, even when the receiver was the
   uniquely owned local array with spare capacity. The
   general JIT now appends inline under exactly the
   copy-on-write uniqueness proof the VM handler makes -
   the writeback slot and the receiver operand are the
   array's two owners - and takes the helper with the
   operands intact for a shared receiver, a full array
   that must grow, or a queued finalizer. The helper-call
   bound below fails on the helper path. */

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
                             "push program did not compile");
#endif
}

void test_regression_214_jit_array_push_inline(void) {
    /* Hot push loop from empty: growth trips take the
       helper, spare-capacity trips append inline, and the
       checksum proves every element landed. */
    {
        RunResult hot = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
            "ARRAY END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\txs.push(i)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(xs.sum())\n"
            "\tprint(len(xs))\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("199990000\n20000\n",
                                 hot.output);
#if FREYA_JIT_SUPPORTED
        {
            char message[160];
            snprintf(message, sizeof message,
                     "hot push loop took the helper per trip: "
                     "%zu helper calls over 20000 trips",
                     hot.stats.jit_helper_calls);
            TEST_ASSERT_TRUE_MESSAGE(
                hot.stats.jit_helper_calls < 1000, message);
        }
#endif
    }

    /* A shared receiver copies on write: the alias keeps
       the old length and contents. Heap elements move into
       the spare slot with their ownership intact. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF string = "
        "ARRAY \"a\", \"b\" END\n"
        "\tIMMUTABLE VALUE VARIABLE alias: ARRAY OF string = xs\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\txs.push(\"x{i}\")\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(len(alias))\n"
        "\tprint(len(xs))\n"
        "\tprint(xs AT 2)\n"
        "\tprint(xs AT 101)\n"
        "END FUNCTION main\n",
        0, "2\n102\nx0\nx99\n");
}
