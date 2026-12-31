#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: explicit task ownership tracked only direct
   bindings. A task stored in a struct field or a container
   was must-use at nobody: the container could be dropped,
   overwritten, or cleared with the task inside and only the
   block_on_task runtime boundary complained, if the task
   was still pending. A reference alias consumed or joined
   through one name left the owner name live, so spawning
   into a joined group and borrowing after consumption were
   runtime errors at best. DEFER captured by value, so a
   borrow-only cleanup consumed the task and a cleanup that
   awaited or detached it made every borrow before scope
   exit a use-after-consume.

   Places now carry the obligation: storing into a local
   array, map, struct field, tuple, or enum payload
   transfers it to that place, reading the element or field
   out transfers it exactly once, and scope exit, overwrite,
   clear, and removal without consuming each stored task
   are E1604 naming the place. A reference alias names the
   same place as its owner. DEFER AWAIT, detach, and join
   count as the one consumption, deferred to scope exit.
   Stores and consumptions that cannot be tracked (SHARED
   containers, dynamic map keys and indexes, reference
   parameters and captures, map get, clone and share) are
   plain checker errors. A group spawns and joins directly
   through its place (a struct field, an array element, a
   map entry, a tuple element) with no reference alias
   workaround: a MUTABLE VALUE SELF method, a property
   setter, a trait or dynamic method, and a mutating core
   method all write back into a mutable place, which is a
   mutable or reference root through mutable fields, tuple
   elements, array elements, and map entries, and nothing
   else. The teeth are behavioral in the VM and the JIT:
   without place tracking the drop, overwrite, and clear
   cases compile; without alias resolution the
   spawn-after-join cases compile; without deferred
   consumption the DEFER cases are double consumptions;
   without place write-back the advance cases read the old
   value back, and without copy-on-write on the store the
   alias case observes the mutation. */

static void expect_both_modes(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

static void expect_error_code(const char *source,
                              const char *needle,
                              const char *code) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, code), result.diagnostics);
    /* Plain errors only: no migration hint. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
}

static void expect_plain_error(const char *source,
                               const char *needle) {
    expect_error_code(source, needle, "E1604");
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
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD task: Task OF integer\n"
    "END STRUCTURE Holder\n"
    "PRIVATE STRUCTURE PairHolder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD a: Task OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD b: Task OF integer\n"
    "END STRUCTURE PairHolder\n"
    "PRIVATE STRUCTURE GroupHolder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD group: TaskGroup\n"
    "END STRUCTURE GroupHolder\n"
    "PRIVATE STRUCTURE Bag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD tasks: ARRAY OF "
    "(Task OF integer)\n"
    "END STRUCTURE Bag\n"
    "PRIVATE STRUCTURE GroupBag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD groups: ARRAY OF "
    "TaskGroup\n"
    "END STRUCTURE GroupBag\n"
    "PRIVATE STRUCTURE ImmutableGroupHolder:\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD group: TaskGroup\n"
    "END STRUCTURE ImmutableGroupHolder\n"
    "PRIVATE TRAIT Bump:\n"
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
    "RETURNS IMMUTABLE VALUE integer\n"
    "END TRAIT Bump\n"
    "PRIVATE STRUCTURE Counter:\n"
    "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
    "END STRUCTURE Counter\n"
    "IMPLEMENT Counter:\n"
    "\tPUBLIC FUNCTION advance(MUTABLE VALUE SELF: "
    "Counter) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND SELF.current + 1 TO SELF.current\n"
    "\t\tRETURN SELF.current\n"
    "\t  END FUNCTION advance\n"
    "END IMPLEMENT Counter\n"
    "IMPLEMENT Bump FOR Counter:\n"
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Counter) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND SELF.current + 1 TO SELF.current\n"
    "\t\tRETURN SELF.current\n"
    "\t  END FUNCTION bump\n"
    "END IMPLEMENT Counter\n"
    "PRIVATE STRUCTURE CounterHolder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD counter: Counter\n"
    "\tPUBLIC MUTABLE VALUE FIELD counters: ARRAY OF "
    "Counter\n"
    "\tPUBLIC MUTABLE VALUE FIELD by_name: Map OF string "
    "TO Counter\n"
    "\tPUBLIC MUTABLE VALUE FIELD dynamic_counter: "
    "SHARED DYNAMIC Bump\n"
    "END STRUCTURE CounterHolder\n"
    "PRIVATE STRUCTURE ImmutableCounterHolder:\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD counter: Counter\n"
    "END STRUCTURE ImmutableCounterHolder\n"
    "PRIVATE CLASS Box:\n"
    "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
    "\tEXPORT CONSTRUCTOR(IMMUTABLE VALUE n: integer):\n"
    "\t\tBIND n TO SELF.n\n"
    "\tEND CONSTRUCTOR\n"
    "\tEXPORT PROPERTY doubled: IMMUTABLE VALUE integer:\n"
    "\t\tRETURN SELF.n * 2\n"
    "\tEND PROPERTY doubled\n"
    "\tEXPORT PROPERTY doubled SET(IMMUTABLE VALUE "
    "value: integer):\n"
    "\t\tBIND value / 2 TO SELF.n\n"
    "\tEND PROPERTY doubled\n"
    "\tEXPORT FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tRETURN SELF.n\n"
    "\tEND FUNCTION get\n"
    "END CLASS Box\n"
    "PRIVATE STRUCTURE BoxHolder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD box: Box\n"
    "END STRUCTURE BoxHolder\n";

static char source_buffer[16384];

static const char *with_head(const char *body) {
    snprintf(source_buffer, sizeof source_buffer, "%s%s", head,
             body);
    return source_buffer;
}

/* Wrap statements in an asynchronous run driven by main. */
static const char *run_body(const char *body) {
    snprintf(source_buffer, sizeof source_buffer,
             "%s"
             "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS "
             "IMMUTABLE VALUE Future OF void:\n"
             "%s"
             "END FUNCTION run\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n"
             "\tblock_on_task(run())\n"
             "END FUNCTION main\n",
             head, body);
    return source_buffer;
}

void test_regression_249_task_ownership_places(void) {
    /* Stored tasks consumed from their places: array push
       and literal elements, a struct field, a map element
       with its replaced previous value, a bag field holding
       the whole container, and a group in a struct field. */
    expect_both_modes(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION drain(IMMUTABLE VALUE "
            "tasks: ARRAY OF (Task OF integer)) RETURNS "
            "IMMUTABLE VALUE Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tFOR IMMUTABLE VALUE task: Task OF integer IN "
            "tasks:\n"
            "\t\tBIND total + AWAIT task TO total\n"
            "\t  END\n"
            "\tRETURN total\n"
            "END FUNCTION drain\n"
            "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS "
            "IMMUTABLE VALUE Future OF integer:\n"
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY END\n"
            "\ttasks.push(spawn_task(work(1)))\n"
            "\ttasks.push(spawn_task(work(2)))\n"
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "NEW Holder(task: spawn_task(work(10)))\n"
            "\tMUTABLE VALUE VARIABLE by_name: Map OF string "
            "TO (Task OF integer) = Map OF string TO "
            "(Task OF integer) { \"a\": spawn_task(work(20)) }\n"
            "\tMUTABLE VALUE VARIABLE previous: Maybe OF "
            "(Task OF integer) = by_name.insert(\"a\", "
            "spawn_task(work(30)))\n"
            "\tMUTABLE VALUE VARIABLE total: integer = "
            "AWAIT drain(tasks)\n"
            "\tBIND total + AWAIT holder.task TO total\n"
            "\tMATCH previous:\n"
            "\t\tCASE Some(IMMUTABLE VALUE task):\n"
            "\t\t\tBIND total + AWAIT task TO total\n"
            "\t\t  END\n"
            "\n"
            "\t\tCASE None:\n"
            "\t\t\tprint(0)\n"
            "\t\t  END\n"
            "\t  END\n"
            "\tBIND total + AWAIT by_name AT \"a\" TO total\n"
            "\tMUTABLE VALUE VARIABLE bag: Bag = "
            "NEW Bag(tasks: ARRAY spawn_task(work(40)) END)\n"
            "\tbag.tasks.push(spawn_task(work(50)))\n"
            "\tBIND total + AWAIT drain(bag.tasks) TO total\n"
            "\tMUTABLE VALUE VARIABLE groups: GroupHolder = "
            "NEW GroupHolder(group: NEW TaskGroup())\n"
            "\tIMMUTABLE VALUE VARIABLE grouped: Task OF "
            "integer = groups.group.spawn(work(60))\n"
            "\tAWAIT groups.group.join()\n"
            "\tRETURN total + AWAIT grouped\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(block_on_task(run()))\n"
            "END FUNCTION main\n"),
        "221\n");

    /* A group spawns and joins directly through its place:
       a struct field, an array element, a map entry, a
       tuple element, and a nested field element, with a
       deferred join through a field and a reference alias
       still naming the same place. No alias workaround is
       needed to reach a stored group. */
    expect_both_modes(
        run_body(
            "\tMUTABLE VALUE VARIABLE holder: GroupHolder = "
            "NEW GroupHolder(group: NEW TaskGroup())\n"
            "\tIMMUTABLE VALUE VARIABLE a: Task OF integer = "
            "holder.group.spawn(work(1))\n"
            "\tDEFER AWAIT holder.group.join()\n"
            "\tprint(AWAIT a)\n"
            "\tMUTABLE VALUE VARIABLE groups: ARRAY OF "
            "TaskGroup = ARRAY NEW TaskGroup() END\n"
            "\tIMMUTABLE VALUE VARIABLE b: Task OF integer = "
            "(groups AT 0).spawn(work(2))\n"
            "\tAWAIT (groups AT 0).join()\n"
            "\tprint(AWAIT b)\n"
            "\tMUTABLE VALUE VARIABLE by_name: Map OF string "
            "TO TaskGroup = Map OF string TO TaskGroup "
            "{ \"g\": NEW TaskGroup() }\n"
            "\tIMMUTABLE VALUE VARIABLE c: Task OF integer = "
            "(by_name AT \"g\").spawn(work(3))\n"
            "\tAWAIT (by_name AT \"g\").join()\n"
            "\tprint(AWAIT c)\n"
            "\tMUTABLE VALUE VARIABLE pair: (TaskGroup, "
            "integer) = (NEW TaskGroup(), 0)\n"
            "\tIMMUTABLE VALUE VARIABLE d: Task OF integer = "
            "pair.0.spawn(work(4))\n"
            "\tAWAIT pair.0.join()\n"
            "\tprint(AWAIT d)\n"
            "\tMUTABLE VALUE VARIABLE bag: GroupBag = "
            "NEW GroupBag(groups: ARRAY NEW TaskGroup() "
            "END)\n"
            "\tIMMUTABLE VALUE VARIABLE e: Task OF integer = "
            "(bag.groups AT 0).spawn(work(5))\n"
            "\tAWAIT (bag.groups AT 0).join()\n"
            "\tprint(AWAIT e)\n"
            "\tMUTABLE VALUE VARIABLE aliased: GroupHolder = "
            "NEW GroupHolder(group: NEW TaskGroup())\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: TaskGroup "
            "= aliased.group\n"
            "\tIMMUTABLE VALUE VARIABLE f: Task OF integer = "
            "alias.spawn(work(6))\n"
            "\tAWAIT alias.join()\n"
            "\tprint(AWAIT f)\n"),
        "2\n3\n4\n5\n6\n7\n");

    /* A mutable place receiver writes back for every
       mutating method form: an inherent method through a
       field, an array element, and a map entry, a trait
       method and a dynamic method through a field, a
       property setter through a nested field, and a core
       container method through a map entry. A bare alias
       copy does not observe the mutation. */
    expect_both_modes(
        with_head(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE holder: CounterHolder = "
            "NEW CounterHolder(counter: NEW Counter(current: "
            "1), counters: ARRAY NEW Counter(current: 10) "
            "END, by_name: Map OF string TO Counter "
            "{ \"c\": NEW Counter(current: 100) }, "
            "dynamic_counter: NEW Counter(current: 1000) AS "
            "SHARED DYNAMIC Bump)\n"
            "\tprint(holder.counter.advance())\n"
            "\tprint((holder.counters AT 0).advance())\n"
            "\tprint((holder.by_name AT \"c\").advance())\n"
            "\tprint(holder.counter.bump())\n"
            "\tprint(holder.dynamic_counter.bump())\n"
            "\tprint(holder.dynamic_counter.bump())\n"
            "\tprint(holder.counter.current)\n"
            "\tprint((holder.counters AT 0).current)\n"
            "\tprint((holder.by_name AT \"c\").current)\n"
            "\tMUTABLE VALUE VARIABLE alias: ARRAY OF "
            "Counter = holder.counters\n"
            "\tprint((holder.counters AT 0).advance())\n"
            "\tprint((alias AT 0).current)\n"
            "\tMUTABLE VALUE VARIABLE boxes: BoxHolder = "
            "NEW BoxHolder(box: NEW Box(5))\n"
            "\tBIND 50 TO boxes.box.doubled\n"
            "\tprint(boxes.box.get())\n"
            "\tMUTABLE VALUE VARIABLE lists: Map OF string "
            "TO (ARRAY OF integer) = Map OF string TO "
            "(ARRAY OF integer) { \"a\": ARRAY 1 END }\n"
            "\t(lists AT \"a\").push(2)\n"
            "\tprint(len(lists AT \"a\"))\n"
            "END FUNCTION main\n"),
        "2\n11\n101\n3\n1001\n1002\n3\n11\n101\n12\n11\n25\n2\n");

    /* Reading an element into a binding transfers the
       obligation out; a reference alias borrows and then
       consumes the same place as its owner. */
    expect_both_modes(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)), "
            "spawn_task(work(2)) END\n"
            "\tIMMUTABLE VALUE VARIABLE first: Task OF integer "
            "= tasks AT 0\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: Task OF "
            "integer = tasks AT 1\n"
            "\tprint(alias.is_done())\n"
            "\tprint(AWAIT first)\n"
            "\tprint(AWAIT alias)\n"),
        "false\n2\n3\n");

    /* DEFER consumption is deferred: borrow before exit is
       fine, the cleanup awaits, detaches, and joins at
       scope exit, and a borrow-only cleanup consumes
       nothing. */
    expect_both_modes(
        run_body(
            "\tIMMUTABLE VALUE VARIABLE awaited: Task OF "
            "integer = spawn_task(work(1))\n"
            "\tDEFER print(AWAIT awaited)\n"
            "\tprint(awaited.is_done())\n"
            "\tIMMUTABLE VALUE VARIABLE detached: Task OF "
            "integer = spawn_task(work(2))\n"
            "\tDEFER detach_task(detached)\n"
            "\tprint(detached.is_done())\n"
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE VALUE VARIABLE grouped: Task OF "
            "integer = group.spawn(work(3))\n"
            "\tDEFER AWAIT group.join()\n"
            "\tprint(AWAIT grouped)\n"
            "\tIMMUTABLE VALUE VARIABLE borrowed: Task OF "
            "integer = spawn_task(work(4))\n"
            "\tDEFER print(borrowed.is_done())\n"
            "\tprint(AWAIT borrowed)\n"),
        "false\nfalse\n4\n5\ntrue\n2\n");

    /* Deferred consumption of one field leaves the other
       field's obligation live in the body. */
    expect_both_modes(
        run_body(
            "\tMUTABLE VALUE VARIABLE pair: PairHolder = "
            "NEW PairHolder(a: spawn_task(work(1)), "
            "b: spawn_task(work(2)))\n"
            "\tDEFER detach_task(pair.a)\n"
            "\tprint(AWAIT pair.b)\n"),
        "3\n");

    /* Place drops, overwrites, and removals name the place. */
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY END\n"
            "\ttasks.push(spawn_task(work(1)))\n"),
        "stored in 'tasks AT 0' is not consumed at scope exit");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "NEW Holder(task: spawn_task(work(1)))\n"
            "\tprint(holder.task.is_done())\n"),
        "stored in 'holder.task' is not consumed at scope "
        "exit");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE by_name: Map OF string "
            "TO (Task OF integer) = Map OF string TO "
            "(Task OF integer) { \"a\": spawn_task(work(1)) }\n"),
        "stored in 'by_name AT \"a\"' is not consumed");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)) "
            "END\n"
            "\tBIND ARRAY END TO tasks\n"),
        "stored in 'tasks' is overwritten");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)) "
            "END\n"
            "\ttasks.clear()\n"),
        "removed by clear without being consumed");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)) "
            "END\n"
            "\ttasks.pop()\n"),
        "holding a task or task group is discarded");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "NEW Holder(task: spawn_task(work(1)))\n"
            "\tBIND spawn_task(work(2)) TO holder.task\n"
            "\tprint(AWAIT holder.task)\n"),
        "stored in 'holder.task' is overwritten");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)), "
            "spawn_task(work(2)) END\n"
            "\tprint(AWAIT tasks AT 0)\n"
            "\tprint(AWAIT tasks AT 0)\n"
            "\tprint(AWAIT tasks AT 1)\n"),
        "task 'tasks AT 0' is already consumed");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)), "
            "spawn_task(work(2)) END\n"
            "\tFOR IMMUTABLE VALUE task: Task OF integer IN "
            "tasks:\n"
            "\t\tprint(AWAIT task)\n"
            "\t\tBREAK\n"
            "\t  END\n"),
        "is not consumed at scope exit");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)) "
            "END\n"
            "\tFOR IMMUTABLE REFERENCE task: Task OF integer "
            "IN tasks:\n"
            "\t\tprint(task.is_done())\n"
            "\t  END\n"),
        "is not consumed at scope exit");

    /* Untrackable stores and reads are plain errors. */
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: SHARED ARRAY OF "
            "(Task OF integer) = ARRAY END AS SHARED ARRAY OF "
            "(Task OF integer)\n"
            "\ttasks.push(spawn_task(work(1)))\n"),
        "cannot be stored in a SHARED container");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)) "
            "END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tprint(AWAIT tasks AT i)\n"),
        "cannot be consumed through a dynamic index");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE by_name: Map OF string "
            "TO (Task OF integer) = Map OF string TO "
            "(Task OF integer) { }\n"
            "\tMUTABLE VALUE VARIABLE key: string = \"a\"\n"
            "\tby_name.insert(key, spawn_task(work(1)))\n"),
        "cannot be stored under a dynamic map key");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE by_name: Map OF string "
            "TO (Task OF integer) = Map OF string TO "
            "(Task OF integer) { \"a\": spawn_task(work(1)) }\n"
            "\tprint(by_name.get(\"a\").is_some())\n"
            "\tprint(AWAIT by_name AT \"a\")\n"),
        "reading a task or task group with get copies it");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY spawn_task(work(1)) "
            "END\n"
            "\tMUTABLE VALUE VARIABLE copy: ARRAY OF "
            "(Task OF integer) = tasks.clone()\n"
            "\tFOR IMMUTABLE VALUE task: Task OF integer IN "
            "copy:\n"
            "\t\tprint(AWAIT task)\n"
            "\t  END\n"),
        "cannot be cloned");

    /* Reference aliases share the owner's state. */
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: Task OF "
            "integer = task\n"
            "\tprint(AWAIT task)\n"
            "\tprint(alias.is_done())\n"),
        "used after it was consumed");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE task: Task OF integer = "
            "spawn_task(work(1))\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: Task OF "
            "integer = task\n"
            "\tprint(AWAIT alias)\n"
            "\tprint(AWAIT task)\n"),
        "already consumed");
    expect_plain_error(
        with_head(
            "PRIVATE ASYNCHRONOUS FUNCTION take_ref(IMMUTABLE "
            "REFERENCE task: Task OF integer) RETURNS "
            "IMMUTABLE VALUE Future OF integer:\n"
            "\tRETURN AWAIT task\n"
            "END FUNCTION take_ref\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n"),
        "borrowed through a reference and cannot be consumed");
    expect_plain_error(
        with_head(
            "PRIVATE FUNCTION stash(IMMUTABLE REFERENCE tasks: "
            "ARRAY OF (Task OF integer)) RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\ttasks.push(spawn_task(work(1)))\n"
            "END FUNCTION stash\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n"),
        "cannot be stored through a reference parameter");
    expect_plain_error(
        with_head(
            "PRIVATE FUNCTION drain(IMMUTABLE VALUE tasks: "
            "ARRAY OF (Task OF integer)) RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(len(tasks))\n"
            "END FUNCTION drain\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n"),
        "stored in 'tasks' is not consumed at scope exit");

    /* Spawning into a joined, detached, or transferred
       group is static through every name. */
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: TaskGroup "
            "= group\n"
            "\tAWAIT alias.join()\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= group.spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "cannot spawn into task group 'group' after it was "
        "joined");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE holder: GroupHolder = "
            "NEW GroupHolder(group: NEW TaskGroup())\n"
            "\tdetach_group(holder.group)\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= holder.group.spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "cannot spawn into task group 'holder.group' after "
        "it was joined");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE group: TaskGroup = "
            "NEW TaskGroup()\n"
            "\tdetach_group(group)\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= group.spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "cannot spawn into task group 'group' after it was "
        "joined");

    /* DEFER consumption is exactly once. */
    expect_plain_error(
        run_body(
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= spawn_task(work(1))\n"
            "\tDEFER detach_task(task)\n"
            "\tprint(AWAIT task)\n"),
        "already consumed by a DEFER cleanup");
    expect_plain_error(
        run_body(
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= spawn_task(work(1))\n"
            "\tprint(AWAIT task)\n"
            "\tDEFER detach_task(task)\n"),
        "already consumed");
    expect_plain_error(
        run_body(
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= spawn_task(work(1))\n"
            "\tprint(AWAIT task)\n"
            "\tDEFER print(task.is_done())\n"),
        "used after it was consumed");
    expect_plain_error(
        run_body(
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= spawn_task(work(1))\n"
            "\tDEFER detach_task(task)\n"
            "\tDEFER detach_task(task)\n"),
        "already consumed by a DEFER cleanup");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF "
            "(Task OF integer) = ARRAY END\n"
            "\tDEFER tasks.push(spawn_task(work(1)))\n"),
        "cannot be stored inside DEFER");
    /* Spawning and joining through a place is tracked
       exactly as through a binding, and a dynamic index
       names no trackable group. */
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE groups: ARRAY OF "
            "TaskGroup = ARRAY NEW TaskGroup() END\n"
            "\tAWAIT (groups AT 0).join()\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= (groups AT 0).spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "cannot spawn into task group 'groups AT 0' after "
        "it was joined");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE by_name: Map OF string "
            "TO TaskGroup = Map OF string TO TaskGroup "
            "{ \"g\": NEW TaskGroup() }\n"
            "\tdetach_group(by_name AT \"g\")\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= (by_name AT \"g\").spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "cannot spawn into task group 'by_name AT \"g\"' "
        "after it was joined");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE holder: GroupHolder = "
            "NEW GroupHolder(group: NEW TaskGroup())\n"
            "\tAWAIT holder.group.join()\n"
            "\tAWAIT holder.group.join()\n"),
        "already consumed");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE groups: ARRAY OF "
            "TaskGroup = ARRAY NEW TaskGroup() END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= (groups AT i).spawn(work(1))\n"
            "\tAWAIT (groups AT 0).join()\n"
            "\tprint(AWAIT task)\n"),
        "cannot spawn into a task group through a dynamic "
        "index");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE groups: ARRAY OF "
            "TaskGroup = ARRAY NEW TaskGroup() END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tAWAIT (groups AT i).join()\n"),
        "cannot join a task group through a dynamic index");
    expect_plain_error(
        run_body(
            "\tMUTABLE VALUE VARIABLE holder: GroupHolder = "
            "NEW GroupHolder(group: NEW TaskGroup())\n"
            "\tDEFER AWAIT holder.group.join()\n"
            "\tDEFER detach_group(holder.group)\n"),
        "already consumed by a DEFER cleanup");

    /* A mutable place is explicit: an immutable root, an
       immutable value field, and a temporary have no place
       the write-back could land, for a group and for an
       ordinary mutable-self method alike. */
    expect_error_code(
        run_body(
            "\tIMMUTABLE VALUE VARIABLE holder: GroupHolder "
            "= NEW GroupHolder(group: NEW TaskGroup())\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= holder.group.spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "takes mutable variable self but 'holder' is "
        "immutable",
        "E0601");
    expect_error_code(
        run_body(
            "\tMUTABLE VALUE VARIABLE holder: "
            "ImmutableGroupHolder = NEW "
            "ImmutableGroupHolder(group: NEW TaskGroup())\n"
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= holder.group.spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "cannot mutate through an immutable value field",
        "E0601");
    expect_error_code(
        run_body(
            "\tIMMUTABLE VALUE VARIABLE task: Task OF integer "
            "= NEW TaskGroup().spawn(work(1))\n"
            "\tprint(AWAIT task)\n"),
        "must be called on a mutable place",
        "E0602");
    expect_error_code(
        with_head(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE holder: "
            "CounterHolder = NEW CounterHolder(counter: "
            "NEW Counter(current: 1), counters: ARRAY END, "
            "by_name: Map OF string TO Counter { }, "
            "dynamic_counter: NEW Counter(current: 0) AS "
            "SHARED DYNAMIC Bump)\n"
            "\tprint(holder.counter.advance())\n"
            "END FUNCTION main\n"),
        "takes mutable variable self but 'holder' is "
        "immutable",
        "E0601");
    expect_error_code(
        with_head(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE holder: "
            "ImmutableCounterHolder = NEW "
            "ImmutableCounterHolder(counter: NEW "
            "Counter(current: 1))\n"
            "\tprint(holder.counter.advance())\n"
            "END FUNCTION main\n"),
        "cannot mutate through an immutable value field",
        "E0601");
    expect_error_code(
        with_head(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(NEW Counter(current: 1).advance())\n"
            "END FUNCTION main\n"),
        "must be called on a mutable place",
        "E0602");

}
