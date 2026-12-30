#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a method call copied a structure receiver on
   entry, allocating a fresh field array and retaining every
   heap field per call, even though the writeback already
   moved self back into the caller slot on return. A plain
   local receiver now moves into the call with TAKE_LOCAL
   and moves back on return, so the loop below allocates
   nothing per trip in the inlined, non-inlined, and VM
   paths. The allocation bound is the teeth: the copying
   entry allocated once per trip. Arguments mentioning the
   receiver keep the copying load, so an argument aliasing
   the receiver still sees its pre-call value, and a
   receiver shared through a capture or reference cell
   still copies its pointee. */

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

#define WIDE_HEAD                                              \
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
    "END STRUCTURE Wide\n"

#define WIDE_MAIN                                              \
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

static void expect_no_allocation_per_trip(const char *source,
                                          int jit_enabled) {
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
    TEST_ASSERT_EQUAL_STRING("200150000\n20000\nalpha\n",
                             hot.output);
    snprintf(message, sizeof message,
             "method loop allocated %zu times over 20000 "
             "trips (jit=%d): the receiver copy is back",
             delta, jit_enabled);
    /* Compile-time constants only; the copying entry paid
       one structure allocation per trip. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 1000, message);
}

void test_regression_223_method_receiver_move(void) {
    size_t baseline = freya_runtime_live_objects();

    expect_no_allocation_per_trip(
        WIDE_HEAD
        "IMPLEMENT Wide:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.a + 1 TO SELF.a\n"
        "\t\tRETURN SELF.a + SELF.h\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Wide\n" WIDE_MAIN,
        1);
    expect_no_allocation_per_trip(
        WIDE_HEAD
        "IMPLEMENT Wide:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.a + 1 TO SELF.a\n"
        "\t\tRETURN SELF.a + SELF.h\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Wide\n" WIDE_MAIN,
        0);
    /* Non-inlined: the body calls a function, so entry and
       return take the frame and helper paths. */
    expect_no_allocation_per_trip(
        WIDE_HEAD
        "PRIVATE FUNCTION inc(IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN value + 1\n"
        "END FUNCTION inc\n"
        "IMPLEMENT Wide:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND inc(SELF.a) TO SELF.a\n"
        "\t\tRETURN SELF.a + SELF.h\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Wide\n" WIDE_MAIN,
        1);

    /* An argument mentioning the receiver keeps the copy:
       the argument sees the pre-call value, a nested call
       on the receiver runs first, and a capture or
       reference alias observes the writeback. */
    expect_both(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION add_other(MUTABLE VALUE SELF: "
        "Counter, IMMUTABLE VALUE other: Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + 100 TO SELF.value\n"
        "\t\tRETURN other.value\n"
        "\tEND FUNCTION add_other\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION add(MUTABLE VALUE SELF: "
        "Counter, IMMUTABLE VALUE amount: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + amount TO SELF.value\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION add\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(value: 7)\n"
        "\tprint(counter.add_other(counter))\n"
        "\tprint(counter.value)\n"
        "\tprint(counter.add(counter.bump()))\n"
        "\tprint(counter.value)\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE counter () "
        "RETURNS IMMUTABLE VALUE integer THEN counter.value\n"
        "\tprint(counter.bump())\n"
        "\tprint(read())\n"
        "\tMUTABLE REFERENCE VARIABLE alias: Counter = counter\n"
        "\tprint(alias.bump())\n"
        "\tprint(counter.value)\n"
        "\tprint(counter.bump())\n"
        "\tprint(alias.value)\n"
        "END FUNCTION main\n",
        0, "7\n107\n215\n215\n216\n216\n217\n217\n218\n218\n");

    /* An error inside the method still runs deferred
       cleanups that read the receiver at its pre-call
       value: the capture puts the slot in a cell, so the
       entry copies instead of moving. */
    {
        RunResult jit = run_source_options(
            "PRIVATE STRUCTURE Counter:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Counter\n"
            "IMPLEMENT Counter:\n"
            "\tPUBLIC FUNCTION fail(MUTABLE VALUE SELF: "
            "Counter) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND SELF.value + 1 TO SELF.value\n"
            "\t\tRETURN ARRAY 1 END AT 9\n"
            "\tEND FUNCTION fail\n"
            "END IMPLEMENT Counter\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE counter: Counter = "
            "NEW Counter(value: 41)\n"
            "\tDEFER print(counter.value)\n"
            "\tprint(counter.fail())\n"
            "END FUNCTION main\n",
            1, 1);
        RunResult vm = run_source_options(
            "PRIVATE STRUCTURE Counter:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Counter\n"
            "IMPLEMENT Counter:\n"
            "\tPUBLIC FUNCTION fail(MUTABLE VALUE SELF: "
            "Counter) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND SELF.value + 1 TO SELF.value\n"
            "\t\tRETURN ARRAY 1 END AT 9\n"
            "\tEND FUNCTION fail\n"
            "END IMPLEMENT Counter\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE counter: Counter = "
            "NEW Counter(value: 41)\n"
            "\tDEFER print(counter.value)\n"
            "\tprint(counter.fail())\n"
            "END FUNCTION main\n",
            0, 1);
        TEST_ASSERT_EQUAL_INT(1, jit.status);
        TEST_ASSERT_EQUAL_STRING("41\n", jit.output);
        TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    }

    TEST_ASSERT_EQUAL_UINT(baseline,
                           freya_runtime_live_objects());
}
