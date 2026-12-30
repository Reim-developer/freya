#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a REFERENCE pattern binding whose arms only
   read it promoted the payload place on every match: a
   scalar payload materialized a payload slot and a
   reference cell per trip, and a prebuilt enumeration paid
   the promotion walk per trip, even when the scrutinee
   binding was dead after the match and nothing could
   observe the place identity. The compiler now proves
   the elision from the explicit modes: the scrutinee is
   a plain local VALUE binding never aliased before the
   match and never used after it, every REFERENCE pattern
   binding is read only inside call-free arms (no write
   through it, no capture, no reference argument or
   return, no identity comparison, no nested promotion),
   so the binding loads by value and the scrutinee read
   moves as its last use. The allocation bounds are the
   teeth: the scalar rebuild and prebuilt loops allocated
   the materialized slot and the cell per trip before and
   allocate nothing per trip now. The behavior cases pin
   the proof obligations: a scrutinee read or copied
   after the match, a mutation through the binding or a
   prior alias, a call in the arm, a captured binding, an
   identity comparison, a reference argument, a guard
   that fails after promotion, a deferred cleanup, and
   an error in the arm all keep their exact values in
   the VM and the JIT. */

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
        "promotion elision program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "END STRUCTURE Wide\n"

static void expect_no_allocation_per_trip(const char *source,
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
             "read-only reference pattern loop allocated "
             "%zu times over 20000 trips (jit=%d): the "
             "promotion is back",
             delta, jit_enabled);
    /* Compile-time constants only; the promoting form
       paid a materialized payload slot and a reference
       cell on every trip. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 10000, message);
}

void test_regression_231_reference_pattern_promotion_elision(
    void) {
    size_t baseline = freya_runtime_live_objects();
    static const char *const rebuild =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(i)\n"
        "\t\tBIND total + MATCH m { CASE Some(IMMUTABLE "
        "REFERENCE n) THEN n, CASE None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    static const char *const prebuilt =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH m { CASE Some(IMMUTABLE "
        "REFERENCE n) THEN n, CASE None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";

    expect_no_allocation_per_trip(rebuild, "199990000\n", 1);
    expect_no_allocation_per_trip(rebuild, "199990000\n", 0);
    expect_no_allocation_per_trip(prebuilt, "140000\n", 1);
    expect_no_allocation_per_trip(prebuilt, "140000\n", 0);

    /* Read-only wider, heap, nested, structure-field, and
       tuple reference bindings with a dead scrutinee, a
       guard, a statement arm rebinding a plain local, and
       a mutable reference binding that is only read. */
    expect_both(
        WIDE_HEAD
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD m: Maybe OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(i, 7, \"alpha\"))\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "REFERENCE p) THEN p.a + p.h, CASE None THEN 0 } "
        "TO total\n"
        "\t\tMUTABLE VALUE VARIABLE s: Maybe OF string = "
        "Some(\"alpha\")\n"
        "\t\tBIND total + MATCH s { CASE Some(MUTABLE "
        "REFERENCE t) IF t EQUAL \"alpha\" THEN 1, CASE "
        "_ THEN 0 } TO total\n"
        "\t\tMUTABLE VALUE VARIABLE nested: Maybe OF (Maybe "
        "OF integer) = Some(Some(3))\n"
        "\t\tMATCH nested:\n"
        "\t\t\tCASE Some(Some(IMMUTABLE REFERENCE n)):\n"
        "\t\t\t\tBIND total + n TO total\n"
        "\t\t\tEND\n"
        "\t\t\tCASE _:\n"
        "\t\t\t\tBIND total + 100 TO total\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(m: Some(5), tag: 1)\n"
        "\t\tBIND total + MATCH holder { CASE Holder { m: "
        "Some(IMMUTABLE REFERENCE n), .. } THEN n, CASE _ "
        "THEN 0 } TO total\n"
        "\t\tMUTABLE VALUE VARIABLE pair: (Maybe OF integer, "
        "integer) = (Some(2), 4)\n"
        "\t\tBIND total + MATCH pair { CASE (Some(IMMUTABLE "
        "REFERENCE n), IMMUTABLE VALUE other) THEN n + "
        "other, CASE _ THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        0, "521500\n");

    /* A scrutinee copied after the match observes the
       promotion sharing, so the candidate is invalidated
       by the later use: mutating through the copy reaches
       the original. A scrutinee read after a mutation
       through the binding likewise keeps the promotion. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tprint(MATCH m { CASE Some(IMMUTABLE REFERENCE n) "
        "THEN n, CASE None THEN 0 })\n"
        "\tMUTABLE VALUE VARIABLE copy: Maybe OF integer "
        "= m\n"
        "\tMATCH copy:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE x):\n"
        "\t\t\tBIND 99 TO x\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(0))\n"
        "\tprint(copy.value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF integer = "
        "Some(1)\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 42 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(w.value_or(0))\n"
        "END FUNCTION main\n",
        0, "7\n99\n99\n42\n");

    /* A call in the arm can mutate the place through the
       scrutinee itself, a nested reference match can
       mutate it through a second promotion, and an
       identity comparison names the place: each keeps
       the promotion and its exact observation. */
    expect_both(
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE m: Maybe "
        "OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 99 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN 0\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tprint(MATCH m { CASE Some(IMMUTABLE REFERENCE n) "
        "THEN bump(m) + n, CASE None THEN 0 })\n"
        "\tMUTABLE VALUE VARIABLE k: Maybe OF integer = "
        "Some(7)\n"
        "\tMATCH k:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tMATCH k:\n"
        "\t\t\t\tCASE Some(IMMUTABLE REFERENCE x):\n"
        "\t\t\t\t\tBIND 55 TO x\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE None:\n"
        "\t\t\t\t\tprint(\"none\")\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\t\tprint(n)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE whole: Maybe OF integer = "
        "Some(11)\n"
        "\tprint(MATCH whole { CASE IMMUTABLE REFERENCE "
        "alias @ Some(IMMUTABLE REFERENCE n) THEN CHOOSE 1 "
        "WHEN alias IDENTICAL TO whole OTHERWISE 0, CASE "
        "None THEN 0 })\n"
        "END FUNCTION main\n",
        0, "99\n55\n1\n");

    /* Passing the binding by reference, capturing it, and
       a failing guard after promotion all keep the place
       observable exactly as before. */
    expect_both(
        "PRIVATE FUNCTION set(IMMUTABLE REFERENCE n: integer) "
        "RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND 77 TO n\n"
        "END FUNCTION set\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tset(n)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE read: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION () "
        "RETURNS IMMUTABLE VALUE integer THEN 0\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND ANONYMOUS FUNCTION CAPTURE IMMUTABLE "
        "REFERENCE n () RETURNS IMMUTABLE VALUE integer "
        "THEN n TO read\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 100 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(read())\n"
        "\tMUTABLE VALUE VARIABLE g: Maybe OF integer = "
        "Some(7)\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF integer "
        "= g\n"
        "\tprint(MATCH g { CASE Some(IMMUTABLE REFERENCE n) "
        "IF n GREATER THAN 100 THEN 1, CASE Some(IMMUTABLE "
        "VALUE n) THEN n, CASE None THEN 0 })\n"
        "\tIMMUTABLE VALUE VARIABLE after: Maybe OF integer "
        "= g\n"
        "\tMATCH g:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 42 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(after.value_or(0))\n"
        "\tprint(before.value_or(0))\n"
        "END FUNCTION main\n",
        0, "77\n100\n7\n42\n7\n");

    /* A deferred cleanup observing the scrutinee and an
       error after a mutation through the binding unwind
       exactly as before; an error in a read-only arm with
       a dead scrutinee still reports and unwinds. */
    expect_both(
        "PRIVATE FUNCTION fail() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tDEFER print(m.value_or(0))\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 9 TO n\n"
        "\t\t\tRETURN 10 DIV 0\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tRETURN 0\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN 1\n"
        "END FUNCTION fail\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(fail())\n"
        "END FUNCTION main\n",
        1, "9\n");
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tDEFER print(total)\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tBIND MATCH m { CASE Some(IMMUTABLE REFERENCE n) "
        "THEN n DIV 0, CASE None THEN 0 } TO total\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        1, "0\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "promotion elision leaked or double-released a "
        "value");
}
