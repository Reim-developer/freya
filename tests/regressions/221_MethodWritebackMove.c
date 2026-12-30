#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a method call copied the receiver on entry,
   copied self back to the writeback slot on return, and
   then released the self copy, so every call paid two
   structure allocations plus the field retains and
   releases of the second copy. The writeback now moves:
   the splice exit takes a plain self slot with
   TAKE_LOCAL and stores it into the caller slot, and the
   VM and JIT return handlers move a plain self slot the
   same way. A self slot shared through a capture or
   reference cell still copies its pointee, so a closure
   capturing self keeps reading it after the return. The
   allocation bound below fails on the copying writeback:
   a wide receiver allocated twice per trip there and
   once per trip now, in the inlined, non-inlined, and VM
   paths alike. */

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
                             "method program did not compile");
#endif
}

#define COUNTER                                                \
    "PRIVATE STRUCTURE Counter:\n"                             \
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"                          \
    "END STRUCTURE Counter\n"                                  \
    "IMPLEMENT Counter:\n"                                     \
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Counter) "  \
    "RETURNS IMMUTABLE VALUE integer:\n"                                       \
    "\t\tBIND SELF.value + 1 TO SELF.value\n"                  \
    "\t\tRETURN SELF.value\n"                                  \
    "\tEND FUNCTION bump\n"                                    \
    "\tPUBLIC FUNCTION add_other(MUTABLE VALUE SELF: "      \
    "Counter, IMMUTABLE VALUE other: Counter) RETURNS IMMUTABLE VALUE integer:\n"              \
    "\t\tBIND SELF.value + 100 TO SELF.value\n"                \
    "\t\tRETURN other.value\n"                                 \
    "\tEND FUNCTION add_other\n"                               \
    "\tPUBLIC FUNCTION bumped(MUTABLE VALUE SELF: "         \
    "Counter) RETURNS IMMUTABLE VALUE Counter:\n"                              \
    "\t\tBIND SELF.value + 1 TO SELF.value\n"                  \
    "\t\tRETURN SELF\n"                                        \
    "\tEND FUNCTION bumped\n"                                  \
    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE "            \
    "integer:\n"                                               \
    "\t\tRETURN SELF.value\n"                                  \
    "\tEND FUNCTION get\n"                                     \
    "\tPUBLIC FUNCTION fail(MUTABLE VALUE SELF: "           \
    "Counter) RETURNS IMMUTABLE VALUE integer:\n"                              \
    "\t\tBIND SELF.value + 1 TO SELF.value\n"                  \
    "\t\tRETURN ARRAY 1 END AT 9\n"                            \
    "\tEND FUNCTION fail\n"                                    \
    "END IMPLEMENT Counter\n"

#define WIDE                                                   \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD c: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD d: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD e: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD f: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD g: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"                            \
    "END STRUCTURE Wide\n"                                    \
    "IMPLEMENT Wide:\n"                                        \
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Wide) "     \
    "RETURNS IMMUTABLE VALUE integer:\n"                                       \
    "\t\tBIND SELF.a + 1 TO SELF.a\n"                          \
    "\t\tRETURN SELF.a + SELF.h\n"                             \
    "\tEND FUNCTION bump\n"                                    \
    "END IMPLEMENT Wide\n"                                     \
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"                  \
    "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(0, 1, 2, 3, "    \
    "4, 5, 6, 7, \"alpha\")\n"                                 \
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"                  \
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"                      \
    "\tWHILE i LESS THAN 20000:\n"                             \
    "\t\tBIND total + item.bump() TO total\n"                  \
    "\t\tBIND i + 1 TO i\n"                                    \
    "\tEND\n"                                                  \
    "\tprint(total)\n"                                         \
    "\tprint(item.a)\n"                                        \
    "\tprint(item.name)\n"                                     \
    "END FUNCTION main\n"

static void expect_one_allocation_per_trip(const char *source,
                                           int jit_enabled,
                                           const char *output) {
    RunResult warm = run_source_options(source, jit_enabled, 1);
    size_t before;
    size_t delta;
    RunResult hot;
    char message[160];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                  warm.diagnostics);
    before = freya_runtime_total_allocations();
    hot = run_source_options(source, jit_enabled, 1);
    delta = freya_runtime_total_allocations() - before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, hot.output);
    snprintf(message, sizeof message,
             "method loop allocated %zu times over 20000 "
             "trips (jit=%d): the writeback copy is back",
             delta, jit_enabled);
    /* One receiver copy per trip, plus compile-time
       constants; the copying writeback paid two per trip. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 30000, message);
}

void test_regression_221_method_writeback_move(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Allocation bound: inlined splice, VM frame return,
       and a non-inlined method whose body calls a
       function, so its return takes the helper path. */
    expect_one_allocation_per_trip(
        WIDE, 1, "200150000\n20000\nalpha\n");
    expect_one_allocation_per_trip(
        WIDE, 0, "200150000\n20000\nalpha\n");
    expect_one_allocation_per_trip(
        "PRIVATE STRUCTURE Wide:\n"
        "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD c: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD d: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD e: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD f: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD g: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "END STRUCTURE Wide\n"
        "PRIVATE FUNCTION inc(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tRETURN value + 1\n"
        "END FUNCTION inc\n"
        "IMPLEMENT Wide:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND inc(SELF.a) TO SELF.a\n"
        "\t\tRETURN SELF.a + SELF.h\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Wide\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(0, 1, 2, "
        "3, 4, 5, 6, 7, \"alpha\")\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + item.bump() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(item.a)\n"
        "\tprint(item.name)\n"
        "END FUNCTION main\n",
        1, "200150000\n20000\nalpha\n");

    /* Capture-cell receiver writeback, an argument aliasing
       the receiver (its copy keeps the pre-call value), a
       returned self independent of the receiver, and an
       immutable method on a name and on a temporary. */
    expect_both(
        COUNTER
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(value: 7)\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE counter () "
        "RETURNS IMMUTABLE VALUE integer THEN counter.value\n"
        "\tprint(counter.add_other(counter))\n"
        "\tprint(counter.value)\n"
        "\tprint(read())\n"
        "\tMUTABLE VALUE VARIABLE copy: Counter = "
        "counter.bumped()\n"
        "\tprint(copy.value)\n"
        "\tprint(counter.value)\n"
        "\tBIND 999 TO copy.value\n"
        "\tprint(counter.get())\n"
        "\tprint(NEW Counter(value: 41).get())\n"
        "END FUNCTION main\n",
        0, "7\n107\n107\n108\n108\n108\n41\n");

    /* A closure capturing self keeps reading the self
       pointee after the return and after a later bump:
       the cell case copies instead of moving. */
    expect_both(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION reader(MUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE SELF () "
        "RETURNS IMMUTABLE VALUE integer THEN SELF.value\n"
        "\tEND FUNCTION reader\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + 10 TO SELF.value\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(value: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() RETURNS IMMUTABLE VALUE integer = "
        "counter.reader()\n"
        "\tprint(counter.value)\n"
        "\tprint(read())\n"
        "\tprint(counter.bump())\n"
        "\tprint(read())\n"
        "\tprint(counter.value)\n"
        "END FUNCTION main\n",
        0, "1\n1\n11\n1\n11\n");

    /* A reference alias receiver mutates the aliased place
       and not a plain copy; a reference field still shares
       its place through the moved writeback while the
       scalar fields stay independent. */
    expect_both(
        "PRIVATE STRUCTURE Inner:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: "
        "Maybe OF Inner\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Outer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\t\tMATCH SELF.next:\n"
        "\t\t\tCASE Some(IMMUTABLE REFERENCE tail):\n"
        "\t\t\t\tBIND tail.value + 10 TO tail.value\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tprint(\"none\")\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE outer: Outer = "
        "NEW Outer(0, Some(NEW Inner(5)))\n"
        "\tMUTABLE VALUE VARIABLE copy: Outer = outer\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: Outer = outer\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND alias.bump() TO i\n"
        "\tEND\n"
        "\tprint(outer.value)\n"
        "\tprint(copy.value)\n"
        "\tMATCH copy.next:\n"
        "\t\tCASE Some(IMMUTABLE VALUE tail):\n"
        "\t\t\tprint(tail.value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "100\n0\n1005\n");

    /* Heap fields survive the move, and a method error
       leaves the receiver at its pre-call value for the
       deferred cleanup that observes it on unwind. */
    expect_both(
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
        "END STRUCTURE Box\n"
        "IMPLEMENT Box:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Box) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE box: Box = NEW Box(0, "
        "\"alpha\", ARRAY 1, 2, 3 END)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND box.bump() TO i\n"
        "\tEND\n"
        "\tprint(box.name)\n"
        "\tprint(box.items AT 2)\n"
        "END FUNCTION main\n",
        0, "alpha\n3\n");
    expect_both(
        COUNTER
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(value: 7)\n"
        "\tDEFER print(counter.value)\n"
        "\tprint(counter.fail())\n"
        "END FUNCTION main\n",
        1, "7\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
