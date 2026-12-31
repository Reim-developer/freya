#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: every spawned task stayed in the scheduler's
   retained list until the outermost block_on_task exit, so
   sequential spawn-and-await kept every leaf future and its
   stack live at once and none returned to the allocation
   pool. Done tasks now compact out of the list as it
   fills; pending tasks stay retained as roots for the
   outermost drop. The case below locks the retained peak
   over 20000 sequential spawns and that a still-pending
   task spawned before the compaction threshold is detached
   and dropped at exit exactly as before. */

void test_regression_217_spawned_list_compaction(void) {
    const char *source =
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, "
        "block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION leaf(IMMUTABLE VALUE value: "
        "integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN value + 1\n"
        "END FUNCTION leaf\n"
        "PRIVATE ASYNCHRONOUS FUNCTION sleeper() "
        "RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tDEFER print(\"dropped\")\n"
        "\tAWAIT asynchronous::sleep(60000)\n"
        "END FUNCTION sleeper\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() "
        "RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE pending: Task OF void = "
        "spawn_task(sleeper())\n"
        "\tdetach_task(pending)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
        "spawn_task(leaf(i))\n"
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
    /* The detached pending sleeper is dropped at the outermost
       exit, running its defer before main prints. */
    TEST_ASSERT_EQUAL_STRING("dropped\n200010000\n",
                             jit.output);
    TEST_ASSERT_TRUE_MESSAGE(
        jit.stats.spawned_tasks_retained_peak <= 2048,
        "done spawned tasks stayed retained");
    TEST_ASSERT_TRUE_MESSAGE(
        vm.stats.spawned_tasks_retained_peak <= 2048,
        "done spawned tasks stayed retained");
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "async program did not compile");
#endif
}
