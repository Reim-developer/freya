#include "freya/gc.h"
#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: building an enumeration with a heap payload
   allocated a one-slot payload array on every construction,
   retaining the enumeration allocated a second slot for the
   copy, and releasing it pooled the slot again, even when
   the payload is a single word - a string, an array, a map,
   a function, or any other shared heap object - that fits
   in the value beside the declaration and variant. A hot
   Maybe OF string or Maybe OF array build-and-match or
   build-and-value_or loop therefore paid the pool, the
   allocation accounting, the collector hook, and the
   general core-method helper per iteration. A single-word
   payload now rides inside the 32-byte value exactly as a
   scalar payload does: construction, retain, and release
   allocate no slot and only adjust the payload refcount,
   match and value_or move or retain the payload in place,
   and the is_some/is_none/is_success/is_failure tests run
   natively when no finalizer is queued. Payloads wider
   than one word - a structure, a tuple, a nested
   enumeration, a range - keep the owned slot, a mutating
   reference walk materializes a private slot before
   writing, and every other semantic - copy independence
   before reference promotion, sharing after it, equality,
   cycle collection through the payload, error spans - is
   unchanged. The allocation and helper bounds below fail
   on the slot representation and pass on the inline one. */

static RunResult run_trips(int trips, int jit_enabled) {
    char source[4096];
    snprintf(
        source, sizeof source,
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: string = \"hello-freya\"\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2, 3, 4 END\n"
        "\tIMMUTABLE VALUE VARIABLE empty: ARRAY OF integer = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN %d:\n"
        "\t\tBIND total + MATCH "
        "Some(Some(s).value_or(\"x\")).is_some() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 } TO total\n"
        "\t\tBIND total + MATCH Some(s) "
        "{ CASE Some(IMMUTABLE VALUE t) THEN MATCH Some(t).is_some() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 }, "
        "CASE None THEN 0 } TO total\n"
        "\t\tIMMUTABLE VALUE VARIABLE m: Maybe OF string = Some(s)\n"
        "\t\tBIND total + MATCH "
        "Some(m.value_or(\"x\")).is_some() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 } TO total\n"
        "\t\tBIND total + MATCH m "
        "{ CASE Some(IMMUTABLE VALUE t) THEN MATCH Some(t).is_some() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 }, "
        "CASE None THEN 0 } TO total\n"
        "\t\tBIND total + MATCH Some(Success OF string AND "
        "string(s).value_or(\"x\")).is_some() "
        "{ CASE TRUE THEN 11, CASE FALSE THEN 0 } TO total\n"
        "\t\tBIND total + Some(xs).value_or(empty) AT 0 "
        "TO total\n"
        "\t\tBIND total + MATCH Some(xs) "
        "{ CASE Some(IMMUTABLE VALUE ys) THEN ys AT 0 + ys AT 3, "
        "CASE None THEN 0 } TO total\n"
        "\t\tIMMUTABLE VALUE VARIABLE a: Maybe OF (ARRAY OF integer) = "
        "Some(xs)\n"
        "\t\tBIND total + a.value_or(empty) AT 3 TO total\n"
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

void test_regression_208_enum_heap_payload_inline(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult small = run_trips(2000, 1);
    size_t allocations_small = freya_runtime_total_allocations();
    RunResult hot = run_trips(20000, 1);
    size_t allocations_hot = freya_runtime_total_allocations();
    RunResult hot_vm = run_trips(20000, 0);
    /* Per trip: five string payload operations worth 11
       each and three array payload operations worth
       1 + 5 + 4, so 65 per trip and 1300000 over
       20000 trips. The integer extraction avoids len,
       whose operand kind the JIT cannot prove after a
       core method, so the helper bound measures the
       enumeration operations themselves. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status, hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1300000\n", hot.output);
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
                 "hot heap enum loop allocated per trip: "
                 "%zu allocations over 20000 trips",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
        snprintf(message, sizeof message,
                 "hot heap enum loop took the general "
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

    /* Reference-pattern mutation of a string payload: the
       copy taken before the promotion keeps the old
       payload, the promoted place reads back through
       value_or, and a copy taken after the promotion
       shares the place. Array payloads keep copy-on-write
       independence from the caller's array and take a
       reference-pattern rebind the same way. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF string = "
        "Some(\"first\")\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF string = m\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE t):\n"
        "\t\t\tBIND \"changed\" TO t\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(\"x\"))\n"
        "\tprint(before.value_or(\"x\"))\n"
        "\tIMMUTABLE VALUE VARIABLE after: Maybe OF string = m\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE t):\n"
        "\t\t\tBIND \"again\" TO t\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(\"x\"))\n"
        "\tprint(after.value_or(\"x\"))\n"
        "\tprint(before.value_or(\"x\"))\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE a: Maybe OF "
        "(ARRAY OF integer) = Some(xs)\n"
        "\txs.push(3)\n"
        "\tprint(a.value_or(ARRAY END).sum())\n"
        "\tprint(xs.sum())\n"
        "\tMATCH a:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE ys):\n"
        "\t\t\tBIND ARRAY 9, 9 END TO ys\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(a.value_or(ARRAY END).sum())\n"
        "\tprint(Some(\"s\").is_some())\n"
        "\tprint(None OF string().is_none())\n"
        "\tprint(Failure OF string AND string(\"bad\")"
        ".is_failure())\n"
        "\tprint(Failure OF string AND string(\"bad\")"
        ".value_or(\"fallback\"))\n"
        "\tprint(None OF string().value_or(\"fallback\"))\n"
        "\tprint(Some(\"keep\").value_or(\"drop\"))\n"
        "\tIMMUTABLE VALUE VARIABLE arr: ARRAY OF (Maybe OF string) = "
        "ARRAY Some(\"one\"), None OF string(), "
        "Some(\"three\") END\n"
        "\tprint(MATCH arr AT 2 "
        "{ CASE Some(IMMUTABLE VALUE t) THEN t, CASE None THEN \"x\" })\n"
        "\tprint(Some(\"eq\") EQUAL Some(\"eq\"))\n"
        "\tprint(Some(\"eq\") EQUAL Some(\"ne\"))\n"
        "END FUNCTION main\n",
        "changed\nfirst\nagain\nagain\nfirst\n3\n6\n18\n"
        "true\ntrue\ntrue\nfallback\nfallback\nkeep\n"
        "three\ntrue\nfalse\n");

    /* A fresh payload whose only reference is the
       enumeration, a fresh default, a nested enumeration
       (wider than one word, so slotted), a structure
       payload (also slotted), a map payload, a function
       payload, and an index step through an array payload
       all keep their exact results on both tiers. */
    expect_both(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(Some(\"fresh\" + \"-string\")"
        ".value_or(\"x\"))\n"
        "\tprint(None OF string().value_or(\"fresh\" + "
        "\"-default\"))\n"
        "\tprint(MATCH Some(Some(\"nested\")) "
        "{ CASE Some(IMMUTABLE VALUE inner) THEN inner.value_or(\"x\"), "
        "CASE None THEN \"x\" })\n"
        "\tIMMUTABLE VALUE VARIABLE p: Maybe OF Point = "
        "Some(NEW Point(x: 7, label: \"pt\"))\n"
        "\tprint(p.value_or(NEW Point(x: 0, label: \"no\"))"
        ".x)\n"
        "\tprint(MATCH p { CASE Some(IMMUTABLE VALUE q) THEN q.label, "
        "CASE None THEN \"x\" })\n"
        "\tMUTABLE VALUE VARIABLE scores: Map OF string TO "
        "integer = Map OF string TO integer "
        "{ \"a\": 5 }\n"
        "\tIMMUTABLE VALUE VARIABLE ms: Maybe OF "
        "(Map OF string TO integer) = Some(scores)\n"
        "\tprint(ms.value_or(Map OF string TO integer { })"
        ".get(\"a\").value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE f: Maybe OF "
        "(Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer) = "
        "Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer THEN x * 3)\n"
        "\tprint(MATCH f { CASE Some(IMMUTABLE VALUE g) THEN g(4), "
        "CASE None THEN 0 })\n"
        "\tIMMUTABLE VALUE VARIABLE xs: Maybe OF (ARRAY OF integer) = "
        "Some(ARRAY 10, 20, 30 END)\n"
        "\tprint(MATCH xs { CASE Some(IMMUTABLE VALUE ys) THEN ys AT 1, "
        "CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        "fresh-string\nfresh-default\nnested\n7\npt\n5\n"
        "12\n20\n");

    /* A cycle through an inline array payload, built
       directly: the array holds an enumeration whose
       payload is the array itself. The collector must
       follow the inline payload edge, reclaim the cycle,
       and release the payload reference exactly once, so
       the live count returns to baseline. Retaining the
       enumeration allocates no slot, and materializing it
       gives a private slot whose write reaches no copy. */
    {
        static FreyaIrEnumDecl decl;
        FreyaValue array = freya_value_array(1);
        FreyaValue cycle = freya_value_enum(
            &decl, 0, freya_value_retain(array));
        FreyaValue retained;
        FreyaValue materialized;
        size_t allocations_before;
        TEST_ASSERT_TRUE(freya_value_enum_is_inline(&cycle));
        allocations_before = freya_runtime_total_allocations();
        retained = freya_value_retain(cycle);
        TEST_ASSERT_EQUAL_UINT(
            allocations_before,
            freya_runtime_total_allocations());
        freya_value_release(retained);
        materialized = freya_value_retain(cycle);
        freya_value_enum_materialize_payload(&materialized);
        TEST_ASSERT_FALSE(
            freya_value_enum_is_inline(&materialized));
        freya_value_release(materialized);
        array.array->items[0] = cycle;
        freya_value_release(array);
        freya_gc_collect();
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "cycle through an inline payload leaked");
    }

    /* Error semantics are unchanged: a failing payload
       expression and a failing value_or default both
       report the same diagnostic on both tiers, and the
       default evaluates even when the value is present. */
    {
        const char *failing =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(Some(ARRAY 10 / 0 END)"
            ".value_or(ARRAY END).sum())\n"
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
            "\tprint(Some(ARRAY 1 END)"
            ".value_or(ARRAY 10 / 0 END).sum())\n"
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
