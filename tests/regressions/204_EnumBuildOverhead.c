#include "freya/gc.h"
#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: building an enumeration with a scalar payload
   allocated a one-slot payload array on every construction,
   retaining the enumeration allocated a second slot for the
   copy, and releasing it pooled the slot again, so a hot
   build-and-match or build-and-value_or loop paid the pool,
   the allocation accounting, and the collector hook per
   iteration for a payload that fits in the value itself.
   The value_or form also paid the general core-method helper
   per iteration. A scalar payload now rides inside the
   32-byte value: construction, retain, and release allocate
   nothing, match reads the payload in place, and value_or
   and the is_some/is_none/is_success/is_failure tests run
   natively when no finalizer is queued. Heap payloads keep
   the owned slot, a mutating reference walk materializes a
   private slot before writing, and every other semantic -
   copy independence before reference promotion, sharing
   after it, equality, error spans - is unchanged. The
   allocation and helper bounds below fail on the slot
   representation and pass on the inline one. */

static RunResult run_trips(int trips, int jit_enabled) {
    char source[4096];
    snprintf(
        source, sizeof source,
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN %d:\n"
        "\t\tBIND total + Some(i).value_or(0) TO total\n"
        "\t\tBIND total + MATCH Some(i + 1) "
        "{ CASE Some(IMMUTABLE VALUE n) THEN n, CASE None THEN 0 } TO total\n"
        "\t\tIMMUTABLE VALUE VARIABLE m: Maybe OF integer = Some(i + 2)\n"
        "\t\tBIND total + m.value_or(0) TO total\n"
        "\t\tBIND total + MATCH m "
        "{ CASE Some(IMMUTABLE VALUE n) THEN n, CASE None THEN 0 } TO total\n"
        "\t\tBIND total + None OF integer().value_or(1) "
        "TO total\n"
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

void test_regression_204_enum_build_overhead(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult small = run_trips(2000, 1);
    size_t allocations_small = freya_runtime_total_allocations();
    RunResult hot = run_trips(20000, 1);
    size_t allocations_hot = freya_runtime_total_allocations();
    RunResult hot_vm = run_trips(20000, 0);
    /* Per trip i: i + (i + 1) + (i + 2) + (i + 2) + 1 =
       4i + 6; over 20000 trips that is
       4 * (0 + ... + 19999) + 6 * 20000 = 800080000. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status, hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("800080000\n", hot.output);
    TEST_ASSERT_EQUAL_INT(hot_vm.status, hot.status);
    TEST_ASSERT_EQUAL_STRING(hot_vm.output, hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.diagnostics, hot.diagnostics);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, small.status,
                                  small.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(hot.stats.jit_compiled >= 1,
                             "hot enum loop did not compile");
    {
        char message[160];
        size_t delta = allocations_hot - allocations_small;
        snprintf(message, sizeof message,
                 "hot scalar enum loop allocated per trip: "
                 "%zu allocations over 20000 trips",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
        snprintf(message, sizeof message,
                 "hot scalar enum loop took the general "
                 "helper per trip: %zu helper calls over "
                 "20000 trips",
                 hot.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(hot.stats.jit_helper_calls < 2000,
                                 message);
    }
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
    (void)allocations_small;
    (void)allocations_hot;
#endif

    /* Every scalar payload kind round-trips through build,
       match, equality, and value_or with its exact bits:
       the extremes of u64, a negative i32, a u32 past the
       signed range, an f32, a character, a boolean, a
       float, and the payload-free variant. */
    expect_both(
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tPoint\n"
        "\tCount(u64)\n"
        "\tFlag(boolean)\n"
        "\tLetter(character)\n"
        "\tSmall(i32)\n"
        "\tUnsigned(u32)\n"
        "\tRatio(f32)\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH Shape::Circle(2.5) "
        "{ CASE Circle(IMMUTABLE VALUE r) THEN r, CASE _ THEN 0.0 })\n"
        "\tprint(MATCH Shape::Point "
        "{ CASE Point THEN 1, CASE _ THEN 0 })\n"
        "\tprint(MATCH Shape::Count(18446744073709551615u64) "
        "{ CASE Count(IMMUTABLE VALUE n) THEN n, CASE _ THEN 0u64 })\n"
        "\tprint(MATCH Shape::Flag(TRUE) "
        "{ CASE Flag(IMMUTABLE VALUE b) THEN b, CASE _ THEN FALSE })\n"
        "\tprint(MATCH Shape::Letter('x') "
        "{ CASE Letter(IMMUTABLE VALUE c) THEN c, CASE _ THEN '?' })\n"
        "\tprint(MATCH Shape::Small(-3i32) "
        "{ CASE Small(IMMUTABLE VALUE n) THEN n, CASE _ THEN 0i32 })\n"
        "\tprint(MATCH Shape::Unsigned(4000000000u32) "
        "{ CASE Unsigned(IMMUTABLE VALUE n) THEN n, CASE _ THEN 0u32 })\n"
        "\tprint(MATCH Shape::Ratio(1.5f32) "
        "{ CASE Ratio(IMMUTABLE VALUE n) THEN n, CASE _ THEN 0.0f32 })\n"
        "\tprint(Some(1) EQUAL Some(1))\n"
        "\tprint(Some(1) EQUAL Some(2))\n"
        "\tprint(None OF integer().is_none())\n"
        "\tprint(Some(3).is_some())\n"
        "\tprint(Success OF integer AND string(4).value_or(0))\n"
        "\tprint(Failure OF integer AND string(\"bad\")"
        ".value_or(9))\n"
        "END FUNCTION main\n",
        "2.5\n1\n18446744073709551615\ntrue\nx\n-3\n"
        "4000000000\n1.5\ntrue\nfalse\ntrue\ntrue\n4\n9\n");

    /* Copy independence before reference promotion, and
       mutation through a reference pattern binding: the
       copy taken before the promotion keeps the old
       payload, the promoted place reads back through
       value_or and match, and a copy taken after the
       promotion shares the place, exactly as a reference
       field copy does. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = Some(7)\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF integer = m\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 99 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(0))\n"
        "\tprint(MATCH m { CASE Some(IMMUTABLE VALUE n) THEN n, "
        "CASE None THEN 0 })\n"
        "\tprint(before.value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE after: Maybe OF integer = m\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 100 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(0))\n"
        "\tprint(after.value_or(0))\n"
        "\tprint(before.value_or(0))\n"
        "END FUNCTION main\n",
        "99\n99\n7\n100\n100\n7\n");

    /* A heap payload keeps the owned slot and its sharing
       semantics: pushing to the caller's array after the
       build does not leak into the enumeration (the same
       copy-on-write result master produces), on both
       tiers. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tIMMUTABLE VALUE VARIABLE m: Maybe OF (ARRAY OF integer) = Some(xs)\n"
        "\txs.push(3)\n"
        "\tprint(m.value_or(ARRAY END).sum())\n"
        "\tprint(MATCH m { CASE Some(IMMUTABLE VALUE ys) THEN ys.sum(), "
        "CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        "3\n3\n");

    /* Error semantics are unchanged: a failing payload
       expression and a failing value_or default both
       report the same diagnostic on both tiers, and the
       default evaluates even when the value is present. */
    {
        const char *failing =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(Some(10 / 0).value_or(0))\n"
            "END FUNCTION main\n";
        RunResult jit = run_source_options(failing, 1, 1);
        RunResult vm = run_source_options(failing, 0, 1);
        TEST_ASSERT_EQUAL_INT(1, jit.status);
        TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
        TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
        TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    }
    {
        const char *failing =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(Some(1).value_or(10 / 0))\n"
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
