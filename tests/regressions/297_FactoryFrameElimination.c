#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a factory function whose body creates and
   returns a closure paid a native frame on every call,
   even in a hot loop that creates one closure per trip,
   because closure creation kept the callee out of the
   splice rules: the leaf rule and the nested-body rule
   both treated MAKE_CLOSURE as naming the callee frame.
   It does not. The capture values are already on the
   operand stack when it runs - an immutable capture load
   retains the value, a mutable or reference capture load
   retains the cell - and its operands are only the
   closure function index and the capture count, so the
   capture loads remap to the inline locals like every
   other local access and the splice exit release drops
   the local references the created closure retained its
   own copies of, exactly as the factory frame exit did.
   Closure creation is now spliceable, so a direct or
   method factory, a guarded closure candidate whose body
   creates a closure, and a map or and_then callback
   creating one all splice; the flagged entry still
   drains finalizers and counts the spliced frame in the
   shared recursion depth, and error attribution still
   names the factory span. The native call counts are
   the teeth: the hot factory loop and the hot
   closure-creating callback loop entered a native frame
   per trip before and enter none after. Capture modes
   and writeback, a conditional factory, an error inside
   the factory before creation with caller defer order,
   a defer-carrying factory on its own frame, a method
   factory writing self back, present and absent map
   receivers, escaping closures, shared captured cells,
   recursion through a factory, and a factory returning
   a closure from a recursive call all stay exact
   against the VM. */

static const char *HOT_FACTORY_SOURCE =
    "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE start: "
    "integer) RETURNS IMMUTABLE VALUE Function() RETURNS "
    "IMMUTABLE VALUE integer:\n"
    "\tMUTABLE VALUE VARIABLE n: integer = start\n"
    "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND n + 1 TO n\n"
    "\t\tRETURN n\n"
    "\tEND\n"
    "END FUNCTION make_counter\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tIMMUTABLE VALUE VARIABLE counter: Function() "
    "RETURNS IMMUTABLE VALUE integer = make_counter(i)\n"
    "\t\tBIND total + counter() + counter() TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *HOT_CALLBACK_SOURCE =
    "PRIVATE FUNCTION apply(IMMUTABLE VALUE make: "
    "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE "
    "VALUE Function() RETURNS IMMUTABLE VALUE integer, "
    "IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
    "integer:\n"
    "\tIMMUTABLE VALUE VARIABLE inner: Function() RETURNS "
    "IMMUTABLE VALUE integer = make(x)\n"
    "\tRETURN inner()\n"
    "END FUNCTION apply\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE seed: integer = 7\n"
    "\tIMMUTABLE VALUE VARIABLE make: "
    "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE "
    "VALUE Function() RETURNS IMMUTABLE VALUE integer = "
    "ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE seed "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
    "Function() RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE "
    "seed, IMMUTABLE VALUE x () RETURNS IMMUTABLE VALUE "
    "integer THEN seed + x\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + apply(make, i) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static void expect_matches_vm(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static void expect_error_matches_vm(const char *source,
                                    const char *expected,
                                    const char *needle) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics, needle), jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static void expect_hot(const char *label, const char *source,
                       const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    char message[128];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    snprintf(message, sizeof message,
             "%s: hot loop still entered native frames: "
             "%zu calls over 20000 trips",
             label, jit.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 10,
                             message);
#else
    (void)label;
    (void)message;
#endif
}

void test_regression_297_factory_frame_elimination(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Per trip i the fresh counter returns i + 1 then
       i + 2; the sum over 20000 trips is
       2 * (0 + ... + 19999) + 3 * 20000 = 400040000.
       Only main compiles: the factory splices into it and
       the created closure splices at both call sites. */
    expect_hot("factory", HOT_FACTORY_SOURCE, "400040000\n");
    /* Per trip i the created closure returns 7 + i; the
       sum is 7 * 20000 + (0 + ... + 19999) = 200130000. */
    expect_hot("callback creation", HOT_CALLBACK_SOURCE,
               "200130000\n");

    /* Immutable VALUE capture reads the value at creation,
       a REFERENCE capture aliases the caller's variable
       through the spliced factory, and a mutable capture
       shared by two closures from one factory call keeps
       one cell after the splice exit releases the factory
       locals. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_adder(IMMUTABLE VALUE base: "
        "integer) RETURNS IMMUTABLE VALUE "
        "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE "
        "base (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
        "VALUE integer THEN base + x\n"
        "END FUNCTION make_adder\n"
        "PRIVATE FUNCTION make_bump(MUTABLE REFERENCE "
        "target: integer) RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "REFERENCE target () RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tBIND target + 1 TO target\n"
        "\t\tRETURN target\n"
        "\tEND\n"
        "END FUNCTION make_bump\n"
        "PRIVATE STRUCTURE CounterPair:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD bump: Function() "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD read: Function() "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END STRUCTURE CounterPair\n"
        "PRIVATE FUNCTION make_pair(IMMUTABLE VALUE start: "
        "integer) RETURNS IMMUTABLE VALUE CounterPair:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = start\n"
        "\tRETURN NEW CounterPair(bump: ANONYMOUS FUNCTION "
        "CAPTURE MUTABLE VALUE n () RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND, read: ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE n () RETURNS IMMUTABLE VALUE integer THEN n)\n"
        "END FUNCTION make_pair\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE base: integer = 100\n"
        "\tIMMUTABLE VALUE VARIABLE add: "
        "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE "
        "VALUE integer = make_adder(base)\n"
        "\tBIND base + 1 TO base\n"
        "\tprint(add(1))\n"
        "\tprint(base)\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 10\n"
        "\tIMMUTABLE VALUE VARIABLE bump: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_bump(n)\n"
        "\tprint(bump())\n"
        "\tprint(n)\n"
        "\tBIND n + 100 TO n\n"
        "\tprint(bump())\n"
        "\tIMMUTABLE VALUE VARIABLE pair: CounterPair = "
        "make_pair(40)\n"
        "\tprint(pair.bump())\n"
        "\tprint(pair.read())\n"
        "\tprint(pair.bump())\n"
        "END FUNCTION main\n",
        "101\n101\n11\n11\n112\n41\n41\n42\n");

    /* A conditional factory returning two different
       closures, a factory calling another factory, and a
       factory whose body calls a closure before creating
       one: the nested bodies splice or take the helper at
       the counted depth, and escaping closures keep their
       per-call cells out of a container. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_step(IMMUTABLE VALUE big: "
        "boolean) RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIF big:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND n + 100 TO n\n"
        "\t\t\tRETURN n\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_step\n"
        "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE "
        "start: integer) RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = start\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION make_shifted(IMMUTABLE VALUE "
        "start: integer) RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Function() "
        "RETURNS IMMUTABLE VALUE integer = "
        "make_counter(start)\n"
        "\tMUTABLE VALUE VARIABLE seen: integer = inner()\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "seen, IMMUTABLE VALUE inner () RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tBIND seen + inner() TO seen\n"
        "\t\tRETURN seen\n"
        "\tEND\n"
        "END FUNCTION make_shifted\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(make_step(TRUE)())\n"
        "\tprint(make_step(FALSE)())\n"
        "\tIMMUTABLE VALUE VARIABLE shifted: Function() "
        "RETURNS IMMUTABLE VALUE integer = make_shifted(10)\n"
        "\tprint(shifted())\n"
        "\tprint(shifted())\n"
        "\tMUTABLE VALUE VARIABLE counters: ARRAY OF "
        "Function() RETURNS IMMUTABLE VALUE integer = ARRAY "
        "END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tcounters.push(make_counter(i * 10))\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint((counters AT 0)())\n"
        "\tprint((counters AT 1)())\n"
        "\tprint((counters AT 2)())\n"
        "\tprint((counters AT 0)())\n"
        "END FUNCTION main\n",
        "100\n1\n23\n36\n1\n11\n21\n2\n");

    /* A method factory writes the mutated self back
       before the splice exit releases its locals, and a
       map callback creating a closure runs for a present
       receiver and not for an absent one. */
    expect_matches_vm(
        "PRIVATE CLASS Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION make_bump(MUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tMUTABLE VALUE VARIABLE start: integer = SELF.n\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "start () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND start + 1 TO start\n"
        "\t\t\tRETURN start\n"
        "\t\tEND\n"
        "\tEND FUNCTION make_bump\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE box: Box = NEW Box(10)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + box.make_bump()() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(box.n)\n"
        "\tIMMUTABLE VALUE VARIABLE fallback: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION () RETURNS IMMUTABLE VALUE integer THEN 0\n"
        "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF integer = "
        "Some(41)\n"
        "\tprint(opt.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE "
        "x: integer) RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE "
        "VALUE x () RETURNS IMMUTABLE VALUE integer THEN "
        "x + 1\n"
        "\tEND).value_or(fallback)())\n"
        "\tIMMUTABLE VALUE VARIABLE absent: Maybe OF integer "
        "= None\n"
        "\tprint(absent.map(ANONYMOUS FUNCTION (IMMUTABLE "
        "VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE IMMUTABLE "
        "VALUE x () RETURNS IMMUTABLE VALUE integer THEN "
        "x + 1\n"
        "\tEND).value_or(fallback)())\n"
        "END FUNCTION main\n",
        "6050\n110\n42\n0\n");

    /* An error inside the factory before creation reports
       the factory span byte for byte as the VM does, the
       caller defer runs on the unwind in VM order, and a
       defer-carrying factory keeps its own frame and its
       cleanup order. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION make_boom(IMMUTABLE VALUE n: "
        "integer) RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE cell: integer = 10 / n\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "cell () RETURNS IMMUTABLE VALUE integer THEN cell\n"
        "END FUNCTION make_boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tprint(make_boom(2)())\n"
        "\tprint(make_boom(0)())\n"
        "END FUNCTION main\n",
        "5\ncleanup\n", "division by zero");
    expect_matches_vm(
        "PRIVATE FUNCTION make_counter() RETURNS IMMUTABLE "
        "VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tDEFER print(\"factory cleanup\")\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE counter: Function() "
        "RETURNS IMMUTABLE VALUE integer = make_counter()\n"
        "\tprint(counter())\n"
        "\tprint(counter())\n"
        "END FUNCTION main\n",
        "factory cleanup\n1\n2\n");

    /* Recursion through a spliced factory still stops at
       the shared depth limit with the VM diagnostic, and
       a factory returning a closure from a recursive call
       terminates and stays exact. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION make_dive() RETURNS IMMUTABLE "
        "VALUE Function(IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE dive: "
        "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE "
        "VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE "
        "n: integer) RETURNS IMMUTABLE VALUE integer THEN n\n"
        "\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "dive (IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE "
        "VALUE integer THEN dive(n + 1) TO dive\n"
        "\tRETURN dive\n"
        "END FUNCTION make_dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(make_dive()(0))\n"
        "END FUNCTION main\n",
        "", "recursion limit");
    expect_matches_vm(
        "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE "
        "depth: integer) RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF depth GREATER THAN 0:\n"
        "\t\tRETURN make_counter(depth - 1)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 40\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + make_counter(3)() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "4100\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
