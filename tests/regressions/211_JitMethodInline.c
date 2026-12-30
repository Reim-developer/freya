#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a small leaf method call took the general
   call helper on every trip, entering a fresh frame buffer
   for a body of a few instructions, while a small leaf free
   function and closure spliced inline. Method calls now
   splice the same way on the general path: the receiver is
   argument zero, and the splice exit copies self back to
   the caller's writeback slot before releasing the callee
   locals, exactly as the RETURN handler orders it. The
   writeback load dereferences a capture or reference cell
   holding self and the store writes through a cell or
   reference in the caller slot. That also fixes the
   non-inlined writeback, which replaced a capture cell in
   the caller slot with the self copy, leaving closures
   reading the stale pointee once the caller tiered up.
   The native-entry bound below fails on the helper path:
   an inlined call enters no native frame. */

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
    "\tPUBLIC FUNCTION add(MUTABLE VALUE SELF: Counter, "   \
    "IMMUTABLE VALUE amount: integer) RETURNS IMMUTABLE VALUE integer:\n"                      \
    "\t\tBIND SELF.value + amount TO SELF.value\n"             \
    "\t\tRETURN SELF.value\n"                                  \
    "\tEND FUNCTION add\n"                                     \
    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE integer:\n"  \
    "\t\tRETURN SELF.value\n"                                  \
    "\tEND FUNCTION get\n"                                     \
    "\tPUBLIC FUNCTION fail(MUTABLE VALUE SELF: "           \
    "Counter) RETURNS IMMUTABLE VALUE integer:\n"                              \
    "\t\tBIND SELF.value + 1 TO SELF.value\n"                 \
    "\t\tRETURN ARRAY 1 END AT 9\n"                           \
    "\tEND FUNCTION fail\n"                                    \
    "END IMPLEMENT Counter\n"

void test_regression_211_jit_method_inline(void) {
    /* Hot mutable-self method loop: exact checksum, and
       almost no native entries once main tiers up, because
       the leaf body splices into the caller. */
    {
        RunResult hot = run_source_options(
            COUNTER
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE counter: Counter = "
            "NEW Counter(value: 0)\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + counter.bump() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(counter.value)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200010000\n20000\n",
                                 hot.output);
#if FREYA_JIT_SUPPORTED
        {
            char message[160];
            snprintf(message, sizeof message,
                     "hot method loop entered native frames "
                     "per trip: %zu entries over 20000 trips",
                     hot.stats.jit_calls);
            TEST_ASSERT_TRUE_MESSAGE(hot.stats.jit_calls < 100,
                                     message);
        }
#endif
    }

    /* Writeback through a capture cell: a closure reading
       the receiver observes every bump, in both engines,
       past the tiering threshold. Arguments and an
       immutable-self method keep their semantics. */
    expect_both(
        COUNTER
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(value: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE counter () "
        "RETURNS IMMUTABLE VALUE integer THEN counter.value\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND total + counter.add(2) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(counter.get())\n"
        "\tprint(read())\n"
        "END FUNCTION main\n",
        0, "10100\n200\n200\n");

    /* An immutable-self method on a temporary receiver
       has no writeback; a method error reports at the
       method's own span in both engines. */
    expect_both(
        COUNTER
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(NEW Counter(value: 41).get())\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = "
        "NEW Counter(value: 7)\n"
        "\tprint(counter.fail())\n"
        "END FUNCTION main\n",
        1, "41\n");
}
