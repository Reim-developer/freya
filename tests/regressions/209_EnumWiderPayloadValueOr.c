#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: value_or and the is_some/is_none/is_success/
   is_failure tests on an enumeration with a wider payload
   (a structure, a tuple, a nested enumeration, or a range,
   carried in the owned payload slot) took the general
   core-method helper on every trip, and the helper retained
   the winning payload or default as a second copy while
   releasing the receiver copy, so a hot loop paid the
   helper dispatch plus a structure or tuple field-array
   allocation and release per operation. The receiver on
   the operand stack is an owned temporary, so the winner
   now transfers out of it through the specialized
   stack-top helper: the payload slot is pooled with its
   contents moved out, the loser releases exactly once,
   and generated code drains any generator-drop finalizer
   that release queued before the next instruction. The
   32-byte value representation is unchanged - a wider
   payload still owns its slot, because growing every
   value to carry one inline would tax every array element
   and structure field. Copy independence before a
   reference pattern binding, sharing after it, mutation
   of the transferred result, cycle collection through
   the payload, finalizer order, and error spans are
   unchanged. The helper-call bound below fails on the
   general-helper path and passes on the transfer path. */

static RunResult run_trips(int trips, int jit_enabled) {
    char source[8192];
    snprintf(
        source, sizeof source,
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Point = NEW Point(x: 7, label: \"pt\")\n"
        "\tIMMUTABLE VALUE VARIABLE fallback: Point = "
        "NEW Point(x: 3, label: \"fb\")\n"
        "\tIMMUTABLE VALUE VARIABLE m: Maybe OF Point = Some(p)\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, integer) = (7, 11)\n"
        "\tIMMUTABLE VALUE VARIABLE pair_fallback: (integer, integer) = (0, 0)\n"
        "\tIMMUTABLE VALUE VARIABLE inner: Maybe OF integer = Some(7)\n"
        "\tIMMUTABLE VALUE VARIABLE inner_fallback: Maybe OF integer = "
        "None OF integer()\n"
        "\tIMMUTABLE VALUE VARIABLE span: range = 2..=9\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN %d:\n"
        "\t\tBIND total + Some(p).value_or(fallback).x "
        "TO total\n"
        "\t\tBIND total + m.value_or(fallback).x TO total\n"
        "\t\tBIND total + Failure OF Point AND Point(p)"
        ".value_or(fallback).x TO total\n"
        "\t\tBIND total + Some(pair).value_or(pair_fallback).0 "
        "TO total\n"
        "\t\tBIND total + Some(inner).value_or(inner_fallback)"
        ".value_or(0) TO total\n"
        "\t\tBIND total + MATCH Some(span).is_some() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 } TO total\n"
        "\t\tBIND total + MATCH Success OF Point AND Point(p)"
        ".is_success() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 } TO total\n"
        "\t\tBIND total + MATCH Failure OF Point AND Point(p)"
        ".is_failure() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        trips);
    return run_source_options(source, jit_enabled, 1);
}

static void expect_both(const char *source, const char *output) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

void test_regression_209_enum_wider_payload_value_or(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult hot = run_trips(20000, 1);
    RunResult hot_vm = run_trips(20000, 0);
    /* Per trip: three structure value_or operations worth
       7 + 7 + 3, a tuple worth 7, a nested enumeration
       worth 7, and three tests worth 11 each, so 64 per
       trip and 1280000 over 20000 trips. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status, hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1280000\n", hot.output);
    TEST_ASSERT_EQUAL_INT(hot_vm.status, hot.status);
    TEST_ASSERT_EQUAL_STRING(hot_vm.output, hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.diagnostics, hot.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(hot.stats.jit_compiled >= 1,
                             "hot wider enum loop did not compile");
    {
        char message[160];
        snprintf(message, sizeof message,
                 "hot wider enum loop took the general "
                 "helper per trip: %zu helper calls over "
                 "20000 trips",
                 hot.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(hot.stats.jit_helper_calls < 2000,
                                 message);
    }
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
#endif

    /* Every wider payload shape, both variants, and the
       tests, on both tiers. The loop makes main compile,
       so the JIT tier really takes the transfer path. */
    expect_both(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(Some(NEW Point(x: 7, label: \"pt\"))"
        ".value_or(NEW Point(x: 0, label: \"no\")).label)\n"
        "\tprint(Failure OF Point AND "
        "Point(NEW Point(x: 9, label: \"bad\"))"
        ".value_or(NEW Point(x: 3, label: \"fb\")).x)\n"
        "\tprint(Success OF Point AND "
        "Point(NEW Point(x: 1, label: \"a\")).is_success())\n"
        "\tprint(Failure OF Point AND "
        "Point(NEW Point(x: 1, label: \"a\")).is_failure())\n"
        "\tprint(Some((7, 11)).value_or((0, 0)).1)\n"
        "\tprint(Some(Some(7)).value_or(None OF integer())"
        ".value_or(0))\n"
        "\tprint(len(Some(2..=9).value_or(0..=0)))\n"
        "\tprint(Some(2..=9).is_some())\n"
        "\tprint(None OF range().is_none())\n"
        "END FUNCTION main\n",
        "pt\n3\ntrue\ntrue\n11\n7\n8\ntrue\ntrue\n");

    /* Reference-pattern mutation of a structure payload:
       the copy taken before the promotion keeps the old
       payload, value_or after the write reads the written
       value, and mutating the transferred result does not
       reach back into the enumeration. */
    expect_both(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 100:\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE p: Maybe OF Point = "
        "Some(NEW Point(x: 7, label: \"pt\"))\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF Point = p\n"
        "\tMATCH p:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE q):\n"
        "\t\t\tBIND NEW Point(x: 8, label: \"changed\") TO q\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(p.value_or(NEW Point(x: 0, label: \"no\")).x)\n"
        "\tprint(before.value_or(NEW Point(x: 0, label: \"no\"))"
        ".x)\n"
        "\tMUTABLE VALUE VARIABLE result: Point = "
        "p.value_or(NEW Point(x: 0, label: \"no\"))\n"
        "\tBIND 99 TO result.x\n"
        "\tprint(result.x)\n"
        "\tprint(p.value_or(NEW Point(x: 0, label: \"no\")).x)\n"
        "END FUNCTION main\n",
        "8\n7\n99\n8\n");

    /* A generator-drop finalizer queued by the loser
       release runs before the next instruction observes
       the program, in a hot loop on both tiers: the
       winning payload's default, the is_some receiver,
       and the losing Failure payload each drop a pulled
       generator whose cleanup prints before the following
       print. */
    {
        const char *source =
            "PRIVATE GENERATOR FUNCTION g(IMMUTABLE VALUE n: integer) "
            "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
            "\tDEFER print(\"cleanup {n}\")\n"
            "\tYIELD n\n"
            "\tYIELD n + 100\n"
            "END FUNCTION g\n"
            "PRIVATE STRUCTURE Holder:\n"
            "\tPUBLIC MUTABLE VALUE FIELD it: Iterator OF integer\n"
            "END STRUCTURE Holder\n"
            "PRIVATE FUNCTION pulled(IMMUTABLE VALUE n: integer) "
            "RETURNS IMMUTABLE VALUE Holder:\n"
            "\tMUTABLE VALUE VARIABLE h: Holder = "
            "NEW Holder(it: g(n))\n"
            "\tprint(h.it.take(1).sum())\n"
            "\tRETURN h\n"
            "END FUNCTION pulled\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 40:\n"
            "\t\tIMMUTABLE VALUE VARIABLE h: Holder = "
            "Some(NEW Holder(it: g(1))).value_or(pulled(2))\n"
            "\t\tprint(\"after value_or\")\n"
            "\t\tprint(h.it.take(1).sum())\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 40:\n"
            "\t\tprint(Some(pulled(3)).is_some())\n"
            "\t\tprint(\"after is_some\")\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 40:\n"
            "\t\tIMMUTABLE VALUE VARIABLE h2: Holder = Failure OF Holder AND "
            "Holder(pulled(4)).value_or(NEW Holder(it: g(5)))\n"
            "\t\tprint(\"after failure\")\n"
            "\t\tprint(h2.it.take(1).sum())\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "END FUNCTION main\n";
        RunResult jit;
        RunResult vm;
        jit = run_source_options(source, 1, 1);
        vm = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
        TEST_ASSERT_NOT_NULL(
            strstr(jit.output, "cleanup 2\nafter value_or"));
        TEST_ASSERT_NOT_NULL(
            strstr(jit.output, "cleanup 3\ntrue\nafter is_some"));
        TEST_ASSERT_NOT_NULL(
            strstr(jit.output, "cleanup 4\nafter failure"));
    }

    /* A cycle through a wider payload, built directly: an
       array holds an enumeration whose tuple payload holds
       the array. value_or transfers the payload out of a
       retained copy; dropping the result and the array
       leaves the cycle for the collector, which must
       reclaim it and return the live count to baseline. */
    {
        static FreyaIrEnumDecl decl;
        FreyaValue array = freya_value_array(1);
        FreyaValue tuple = freya_value_tuple(1);
        FreyaValue cycle;
        FreyaValue stack[2];
        tuple.tuple_fields[0] = freya_value_retain(array);
        cycle = freya_value_enum(&decl, 0, tuple);
        array.array->items[0] = freya_value_retain(cycle);
        stack[0] = cycle;
        stack[1] = freya_value_tuple(1);
        stack[1].tuple_fields[0] = freya_value_integer(0);
        freya_jit_enum_value_or_slotted(stack + 2);
        TEST_ASSERT_EQUAL_INT(FREYA_TYPE_TUPLE, stack[0].kind);
        freya_value_release(stack[0]);
        freya_value_release(array);
        freya_gc_collect();
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "cycle through a wider payload leaked");
    }

    /* Error semantics are unchanged: a failing default
       and a failing payload expression report the same
       diagnostic on both tiers, and the default evaluates
       even when the payload wins. */
    {
        const char *failing =
            "PRIVATE STRUCTURE Point:\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "END STRUCTURE Point\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 100:\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(Some(NEW Point(x: 7))"
            ".value_or(NEW Point(x: 10 / 0)).x)\n"
            "END FUNCTION main\n";
        RunResult jit = run_source_options(failing, 1, 1);
        RunResult vm = run_source_options(failing, 0, 1);
        TEST_ASSERT_EQUAL_INT(1, jit.status);
        TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
