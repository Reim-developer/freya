#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: an async poll freed its defer buffer and
   its suspended stack shell on every suspend and
   allocated both again on the next poll, even though the
   poll stack and saved frames were already recycled. The
   defer buffer now returns to the same VM scratch cache
   the generator pull uses, and the stack shell is reused
   at the next suspend when it still fits. The case below
   locks a defer registered across two awaits per task,
   with exact VM/JIT output. */

void test_regression_215_async_poll_scratch(void) {
    const char *source =
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, "
        "block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION worker(IMMUTABLE VALUE value: "
        "integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tDEFER print(\"done {value}\")\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tRETURN value * 2\n"
        "END FUNCTION worker\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() "
        "RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 50:\n"
        "\t\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
        "spawn_task(worker(i))\n"
        "\t\tBIND total + AWAIT task TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    TEST_ASSERT_NOT_NULL(strstr(jit.output, "done 49\n2450\n"));
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "async program did not compile");
#endif
}
