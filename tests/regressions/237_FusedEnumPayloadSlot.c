#include <stdio.h>
#include <string.h>

#include "freya/jit.h"
#include "freya/tools.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a structure construction whose field
   initializer builds a wider-payload enumeration, such as
   NEW Holder(inner: Some(NEW Wide(...)), tag: 2), paid a
   separate one-slot payload allocation for the Some on
   top of the structure field array, plus the BUILD_ENUM
   helper call that filled it, on every rebuild. The
   construction now fuses the payload slot into the tail
   of the structure field array allocation: one
   allocation carries the fields and the payload slot,
   the enum field points into that tail, and releasing
   the structure releases the payload contents and pools
   the whole allocation once. A retained copy of the
   structure or the enum allocates its own payload slot
   exactly as before, a take that moves the enum out of
   its field materializes a private slot before the enum
   escapes, and replacing the field releases the fused
   payload without pooling the tail. The allocation
   bound is the teeth: the rebuild loop below allocated
   four objects per trip (the items array, the Wide
   field array, the payload slot, and the Holder field
   array) and allocates three now, in both modes. The
   behavior cases pin field replacement, copy and escape
   independence through a reference pattern binding and
   a returned enum, two fused fields built out of order,
   a fused field nested inside another structure, a
   mutable pattern binding over the fused payload, a
   reference cycle through the fused field, and the
   live-object baseline after every case. */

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
    TEST_ASSERT_TRUE_MESSAGE(
        jit.stats.jit_compiled >= 1,
        "fused enum payload program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"   \
    "END STRUCTURE Wide\n"                                     \
    "PRIVATE STRUCTURE Holder:\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD inner: Maybe OF Wide\n"      \
    "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"              \
    "END STRUCTURE Holder\n"

static void expect_fused_allocations(const char *label,
                                     const char *source,
                                     const char *output,
                                     int jit_enabled) {
    RunResult warm = run_source_options(source, jit_enabled, 1);
    size_t before;
    size_t delta;
    RunResult hot;
    char message[160];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                  warm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, warm.output);
    before = freya_runtime_total_allocations();
    hot = run_source_options(source, jit_enabled, 1);
    delta = freya_runtime_total_allocations() - before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, hot.output);
    snprintf(message, sizeof message,
             "fused enum payload %s loop allocated %zu "
             "times over 20000 trips (jit=%d): the "
             "separate payload slot is back",
             label, delta, jit_enabled);
    /* Three allocations per trip plus compilation and
       the prebuilt values; the unfused form paid four
       per trip, over 80000 in total. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 70000, message);
}

void test_regression_237_fused_enum_payload_slot(void) {
    size_t baseline = freya_runtime_live_objects();
    static const char *const rebuild =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(inner: Some(NEW Wide(i, 7, \"alpha\", "
        "ARRAY 1, 2, 3 END)), tag: 2)\n"
        "\t\tMATCH holder.inner:\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\t\tBIND total + p.a + p.items AT 1 + "
        "holder.tag TO total\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tBIND total + 100 TO total\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";

    expect_fused_allocations("rebuild", rebuild,
                             "200070000\n", 1);
    expect_fused_allocations("rebuild", rebuild,
                             "200070000\n", 0);

    /* Replacing the fused field releases the old payload
       and reads the new value, through None and back. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(inner: Some(NEW Wide(3, 7, \"alpha\", "
        "ARRAY 1, 2 END)), tag: 2)\n"
        "\tBIND Some(NEW Wide(10, 1, \"beta\", ARRAY 5 "
        "END)) TO holder.inner\n"
        "\tMATCH holder.inner:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tprint(p.a + p.items AT 0)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tBIND None TO holder.inner\n"
        "\tprint(holder.inner.is_none())\n"
        "\tBIND Some(NEW Wide(20, 1, \"gamma\", ARRAY 6 "
        "END)) TO holder.inner\n"
        "\tprint(holder.inner.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY END)).a)\n"
        "END FUNCTION main\n",
        0, "15\ntrue\n20\n");

    /* A retained copy and a returned enum own private
       payload slots: mutating either through a reference
       pattern binding never reaches the fused original. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION take_inner(MUTABLE VALUE holder: "
        "Holder) RETURNS IMMUTABLE VALUE Maybe OF Wide:\n"
        "\tRETURN holder.inner\n"
        "END FUNCTION take_inner\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(inner: Some(NEW Wide(3, 7, \"alpha\", "
        "ARRAY 1, 2 END)), tag: 2)\n"
        "\tMUTABLE VALUE VARIABLE copy: Holder = holder\n"
        "\tMATCH copy.inner:\n"
        "\t\tCASE Some(MUTABLE REFERENCE p):\n"
        "\t\t\tBIND 99 TO p.a\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH holder.inner:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "take_inner(holder)\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(MUTABLE REFERENCE p):\n"
        "\t\t\tBIND 42 TO p.a\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH holder.inner:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "3\n42\n3\n");

    /* Two fused fields in one construction, built out of
       declaration order, each read through its own tail
       slot. */
    expect_both(
        WIDE_HEAD
        "PRIVATE STRUCTURE Duo:\n"
        "\tPUBLIC MUTABLE VALUE FIELD left: Maybe OF Wide\n"
        "\tPUBLIC MUTABLE VALUE FIELD right: Maybe OF "
        "Wide\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Duo\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE duo: Duo = NEW Duo(tag: "
        "5, right: Some(NEW Wide(20, 1, \"b\", ARRAY 2 "
        "END)), left: Some(NEW Wide(10, 1, \"a\", ARRAY 1 "
        "END)))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = duo.tag\n"
        "\tMATCH duo.left:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tBIND total + p.a TO total\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tBIND total + 100 TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH duo.right:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tBIND total + p.a TO total\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tBIND total + 100 TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(duo.left.is_some())\n"
        "END FUNCTION main\n",
        0, "35\ntrue\n");

    /* A fused field nested inside another structure, and
       a mutable pattern binding over the fused payload
       whose store stays in the binding copy. */
    expect_both(
        WIDE_HEAD
        "PRIVATE STRUCTURE Outer:\n"
        "\tPUBLIC MUTABLE VALUE FIELD mid: Holder\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE outer: Outer = NEW "
        "Outer(mid: NEW Holder(inner: Some(NEW Wide(7, 1, "
        "\"a\", ARRAY 3 END)), tag: 1), tag: 2)\n"
        "\tMATCH outer.mid.inner:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tprint(p.a + p.items AT 0 + outer.mid.tag "
        "+ outer.tag)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(inner: Some(NEW Wide(3, 7, \"alpha\", "
        "ARRAY 1, 2 END)), tag: 2)\n"
        "\tMATCH holder.inner:\n"
        "\t\tCASE Some(MUTABLE VALUE p):\n"
        "\t\t\tBIND 99 TO p.a\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH holder.inner:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "13\n99\n3\n");

    /* A reference cycle through the fused field is
       collected whole; the baseline check below is the
       leak teeth for the collector path. */
    expect_both(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD kids: ARRAY OF "
        "Holder\n"
        "END STRUCTURE Node\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD inner: Maybe OF "
        "Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(inner: Some(NEW Node(a: 3, kids: ARRAY "
        "END)), tag: 2)\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF Holder = "
        "ARRAY holder END\n"
        "\tMATCH holder.inner:\n"
        "\t\tCASE Some(MUTABLE REFERENCE p):\n"
        "\t\t\tBIND xs TO p.kids\n"
        "\t\t\tprint(p.a + p.kids AT 0.tag)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "5\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "fused enum payload slot leaked or freed a live "
        "object");
}
