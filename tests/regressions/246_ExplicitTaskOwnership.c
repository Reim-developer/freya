#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: a spawned task could be dropped, overwritten,
   or left pending at the outermost block_on_task return,
   where it was cancelled with its cleanup failure and exit
   suppressed and no word written at the site. A Task and a
   TaskGroup are now owned values consumed exactly once:
   AWAIT, detach_task, detach_group, group join, and
   transfer to a return, field, container, or value
   parameter consume; is_done, cancel, and a reference
   parameter borrow. A detached task pending at the
   boundary is cancelled with its cleanup suppressed,
   because detach was written; a pending owned task that
   reached the boundary through a container is a runtime
   error whose cleanup failure chains. Group join
   propagates the first failure by completion order after
   cancelling the remaining children, and cancelling the
   join cancels the children. The teeth are behavioral in
   the VM and the JIT: disabling the ownership pass makes
   the rejection cases compile, and dropping the detach
   marking makes the detached boundary case fail. Place
   tracking, reference aliases, and DEFER consumption are
   covered by regression 249. */

static void expect_both_modes(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

static void expect_plain_error(const char *source,
                               const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    /* Plain errors only: no migration hint. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
}

static const char *head =
    "FROM std IMPORT asynchronous\n"
    "FROM std::asynchronous IMPORT spawn_task, block_on_task, "
    "detach_task, detach_group, TaskGroup\n"
    "PRIVATE ASYNCHRONOUS FUNCTION work(IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE Future OF integer:\n"
    "\tAWAIT asynchronous::sleep(1)\n"
    "\tRETURN x + 1\n"
    "END FUNCTION work\n"
    "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE "
    "Future OF void:\n"
    "\tDEFER print(\"slow cleanup\")\n"
    "\tAWAIT asynchronous::sleep(60000)\n"
    "END FUNCTION slow\n";

static char source_buffer[8192];

static const char *with_head(const char *body) {
    snprintf(source_buffer, sizeof source_buffer, "%s%s", head,
             body);
    return source_buffer;
}

void test_regression_246_explicit_task_ownership(void) {
    /* Await consumes; is_done and cancel borrow; a detached
       pending task is cancelled at the boundary with its
       cleanup printed but its failure suppressed. */
    expect_both_modes(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF integer:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(41))\n"
            "\tprint(task.is_done())\n"
            "\tIMMUTABLE VALUE VARIABLE other: Task OF void = "
            "spawn_task(slow())\n"
            "\tdetach_task(other)\n"
            "\tRETURN AWAIT task\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\n"
            "\tprint(\"done\")\n"
            "END FUNCTION main\n"),
        "false\nslow cleanup\n42\ndone\n");

    /* Cancel requests cancellation without consuming;
       cancel and observe through AWAIT re-raises, and
       cancel then detach discards explicitly. */
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF integer:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\ttask.cancel()\n"
            "\tRETURN AWAIT task\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\n"
            "END FUNCTION main\n"),
        "task cancelled");
    expect_both_modes(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF void = "
            "spawn_task(slow())\n"
            "\tAWAIT asynchronous::sleep(10)\n"
            "\tprint(task.cancel())\n"
            "\tdetach_task(task)\n"
            "\tAWAIT asynchronous::sleep(10)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "\tprint(\"done\")\n"
            "END FUNCTION main\n"),
        "true\nslow cleanup\ndone\n");

    /* Transfer: return, value argument, field store, and
       container store with a for-loop consumer. A reference
       parameter borrows and the caller still owns. */
    expect_both_modes(
        with_head(
            "PRIVATE STRUCTURE Holder:\n"
            "\tPUBLIC MUTABLE VALUE FIELD task: Task OF integer\n"
            "END STRUCTURE Holder\n"
            "PRIVATE FUNCTION launch() RETURNS IMMUTABLE VALUE "
            "Task OF integer:\n"
            "\tRETURN spawn_task(work(1))\n"
            "END FUNCTION launch\n"
            "PRIVATE FUNCTION borrow(IMMUTABLE REFERENCE task: "
            "Task OF integer) RETURNS IMMUTABLE VALUE boolean:\n"
            "\tRETURN task.is_done()\n"
            "END FUNCTION borrow\n"
            "PRIVATE ASYNCHRONOUS FUNCTION take(IMMUTABLE VALUE "
            "task: Task OF integer) RETURNS IMMUTABLE VALUE "
            "Future OF integer:\n"
            "\tRETURN AWAIT task\n"
            "END FUNCTION take\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE first: Task OF integer = "
            "launch()\n"
            "\tprint(borrow(first))\n"
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "NEW Holder(task: spawn_task(work(10)))\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY END\n"
            "\ttasks.push(spawn_task(work(20)))\n"
            "\ttasks.push(spawn_task(work(30)))\n"
            "\tMUTABLE VALUE VARIABLE total: integer = AWAIT first\n"
            "\tBIND total + AWAIT take(holder.task) TO total\n"
            "\tFOR IMMUTABLE VALUE task: Task OF integer IN tasks:\n"
            "\t\tBIND total + AWAIT task TO total\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\n"
            "END FUNCTION main\n"),
        "false\n65\n");

    /* Rejection: discarded spawn, unused binding, overwrite,
       branch-only consumption, loop consumption of an outer
       task, use after consume, and an unjoined group. */
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tspawn_task(work(1))\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "a task value is discarded");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\tprint(task.is_done())\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "task 'task' is not consumed at scope exit");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\tBIND spawn_task(work(2)) TO task\n"
            "\tRETURN AWAIT task\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\n"
            "END FUNCTION main\n"),
        "task 'task' is overwritten before it is consumed");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run(IMMUTABLE VALUE "
            "flag: boolean) RETURNS IMMUTABLE VALUE Future OF "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\tIF flag:\n"
            "\t\tprint(AWAIT task)\n"
            "\tEND\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run(TRUE))\n"
            "END FUNCTION main\n"),
        "task 'task' is not consumed at scope exit");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 2:\n"
            "\t\tprint(AWAIT task)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "consumed inside a loop");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\tprint(AWAIT task)\n"
            "\tprint(task.is_done())\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "used after it was consumed");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "group.spawn(work(1))\n"
            "\tprint(AWAIT task)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "task group 'group' is not consumed at scope exit");

    /* Group join success with a nested group spawned inside
       a task; awaiting a handle consumes the handle and the
       group still tracks completion. */
    expect_both_modes(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION inner() RETURNS "
            "IMMUTABLE VALUE Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE VALUE VARIABLE a: Task OF integer = "
            "group.spawn(work(10))\n"
            "\tIMMUTABLE VALUE VARIABLE b: Task OF integer = "
            "group.spawn(work(20))\n"
            "\tIMMUTABLE VALUE VARIABLE total: integer = AWAIT a\n"
            "\tAWAIT group.join()\n"
            "\tRETURN total + AWAIT b\n"
            "END FUNCTION inner\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "group.spawn(inner())\n"
            "\tIMMUTABLE VALUE VARIABLE other: Task OF integer = "
            "group.spawn(work(100))\n"
            "\tAWAIT group.join()\n"
            "\tRETURN AWAIT task + AWAIT other\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(block_on_task(run()))\n"
            "END FUNCTION main\n"),
        "133\n");

    /* First group failure cancels the sibling, its cleanup
       runs, and join re-raises the first failure. */
    expect_error_after_output(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION failer() RETURNS "
            "IMMUTABLE VALUE Future OF void:\n"
            "\tAWAIT asynchronous::sleep(1)\n"
            "\tIMMUTABLE VALUE VARIABLE zero: integer = 0\n"
            "\tprint(1 / zero)\n"
            "END FUNCTION failer\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE VALUE VARIABLE a: Task OF void = "
            "group.spawn(failer())\n"
            "\tIMMUTABLE VALUE VARIABLE b: Task OF void = "
            "group.spawn(slow())\n"
            "\tdetach_task(a)\n"
            "\tdetach_task(b)\n"
            "\tAWAIT group.join()\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "slow cleanup\n", "division by zero");

    /* Cancelling the join cancels the children and the
       cancellation propagates to the awaiter. */
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION joined() RETURNS "
            "IMMUTABLE VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF void = "
            "group.spawn(slow())\n"
            "\tdetach_task(task)\n"
            "\tAWAIT group.join()\n"
            "END FUNCTION joined\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF void = "
            "spawn_task(joined())\n"
            "\tAWAIT asynchronous::sleep(10)\n"
            "\tprint(task.cancel())\n"
            "\tAWAIT task\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "task cancelled");

    /* detach_group detaches every current child; joining
       through a reference parameter is a static error,
       because a reference borrows and the owner still
       consumes the group exactly once. */
    expect_both_modes(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS "
            "IMMUTABLE VALUE Future OF integer:\n"
            "\tAWAIT asynchronous::sleep(1)\n"
            "\tRETURN 7\n"
            "END FUNCTION quick\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF void = "
            "group.spawn(slow())\n"
            "\tdetach_task(task)\n"
            "\tdetach_group(group)\n"
            "\tprint(block_on_task(quick()))\n"
            "\tprint(\"done\")\n"
            "END FUNCTION main\n"),
        "slow cleanup\n7\ndone\n");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION join_ref(MUTABLE "
            "REFERENCE group: TaskGroup) RETURNS IMMUTABLE VALUE "
            "Future OF void:\n"
            "\tAWAIT group.join()\n"
            "END FUNCTION join_ref\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE "
            "VALUE Future OF void:\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tAWAIT join_ref(group)\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "group.spawn(work(1))\n"
            "\tprint(AWAIT task)\n"
            "\tdetach_group(group)\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tblock_on_task(run())\n"
            "END FUNCTION main\n"),
        "borrowed through a reference and cannot be consumed here");

    /* A pending owned task stored in a container and left
       there is a static error naming the place; the
       block_on_task runtime boundary remains the backstop
       for a task that reaches it any other way. */
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION bad_cleanup() RETURNS "
            "IMMUTABLE VALUE Future OF void:\n"
            "\tDEFER print(1 / 0)\n"
            "\tAWAIT asynchronous::sleep(60000)\n"
            "END FUNCTION bad_cleanup\n"
            "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS "
            "IMMUTABLE VALUE Future OF integer:\n"
            "\tRETURN 7\n"
            "END FUNCTION quick\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF void) = ARRAY END\n"
            "\ttasks.push(spawn_task(bad_cleanup()))\n"
            "\tprint(block_on_task(quick()))\n"
            "END FUNCTION main\n"),
        "stored in 'tasks AT 0' is not consumed at scope exit");

    /* Deadlock detection is unchanged. */
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION drain(IMMUTABLE VALUE "
            "tasks: ARRAY OF (Task OF integer)) RETURNS IMMUTABLE "
            "VALUE Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF integer IN tasks:\n"
            "\t\tBIND total + AWAIT task TO total\n"
            "\t  END\n"
            "\tRETURN total\n"
            "END FUNCTION drain\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY END\n"
            "\tIMMUTABLE VALUE VARIABLE stuck: Function() RETURNS "
            "IMMUTABLE VALUE Future OF integer = ASYNCHRONOUS "
            "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE tasks () "
            "RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\t\tAWAIT asynchronous::yield_now()\n"
            "\t\tRETURN AWAIT drain(tasks)\n"
            "\tEND\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(stuck())\n"
            "\ttasks.push(task)\n"
            "\tprint(block_on_task(tasks AT 0))\n"
            "END FUNCTION main\n"),
        "asynchronous deadlock");
}
