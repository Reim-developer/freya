#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a non-elidable REFERENCE pattern binding
   over a prebuilt scrutinee took the shared path handler
   on every trip, even after the first match had already
   promoted the payload place to a reference cell and
   every later load only had to retain that cell. The
   general JIT now walks field and payload steps natively
   on x86-64 and ARM64 through the walk TAKE_PATH already
   used, dereferencing cells on the way in and pushing a
   retained copy of the destination cell, unwrapping one
   capture cell exactly as the shared handler does. A
   destination not yet promoted, an inline payload the
   handler materializes before promoting, an index step,
   and a walk longer than eight steps take the handler
   with the operands intact, so promotion itself, bounds
   diagnostics, and sharing keep the one shared
   implementation. The helper-call bounds are the teeth:
   each hot loop below took the handler per trip before.
   The behavior cases pin mutation through the promoted
   place, copy independence before promotion and sharing
   after it, field, tuple, nested, reference-field, and
   captured-cell destinations, a failing guard, capture,
   an eight-step walk at the native bound and a nine-step
   walk past it, a rebuilt inline payload promoted on
   every trip, an index place and its bounds error, and
   an error after a mutation, in the VM and the JIT. The
   eight-step wider take in the same program also covers
   the walk helper list bound: two cell checks per place
   plus two step checks per step overflowed the old
   24-entry list at that depth. */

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
        "promoted reference program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "END STRUCTURE Wide\n"

static void expect_few_helper_calls(const char *source,
                                    const char *output) {
    RunResult hot = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, hot.output);
#if FREYA_JIT_SUPPORTED
    {
        char message[160];
        snprintf(message, sizeof message,
                 "promoted reference loop took the helper "
                 "per trip: %zu helper calls over 20000 "
                 "trips",
                 hot.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_helper_calls < 1000, message);
    }
#endif
}

void test_regression_233_promoted_reference_path_jit(void) {
    size_t baseline = freya_runtime_live_objects();

    /* The teeth: scalar, wider, and structure-field
       payload places promoted by the first match and read
       through the reference binding for 20000 trips, with
       the scrutinee live after the loop so promotion
       elision cannot apply. */
    expect_few_helper_calls(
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
        "\tprint(total + m.value_or(0))\n"
        "END FUNCTION main\n",
        "140007\n");
    expect_few_helper_calls(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\"))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "REFERENCE p) THEN p.a + p.h, CASE None THEN 0 } "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + w.value_or(NEW Wide(0, 0, "
        "\"x\")).a)\n"
        "END FUNCTION main\n",
        "200003\n");
    expect_few_helper_calls(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD m: Maybe OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(m: Some(5), tag: 1)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH holder { CASE Holder { m: "
        "Some(IMMUTABLE REFERENCE n), .. } THEN n, CASE _ "
        "THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + holder.m.value_or(0))\n"
        "END FUNCTION main\n",
        "100005\n");

    /* Mutation through the promoted place on every trip:
       a copy taken before promotion keeps the old payload,
       a copy taken after it shares the place. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF integer "
        "= m\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tMATCH m:\n"
        "\t\t\tCASE Some(MUTABLE REFERENCE n):\n"
        "\t\t\t\tBIND n + 1 TO n\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tprint(\"none\")\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE after: Maybe OF integer "
        "= m\n"
        "\tprint(m.value_or(0))\n"
        "\tprint(after.value_or(0))\n"
        "\tprint(before.value_or(0))\n"
        "END FUNCTION main\n",
        0, "1007\n1007\n7\n");

    /* Field, tuple, and nested payload walks, each with
       the scrutinee live after the loop. */
    expect_both(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD m: Maybe OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(m: Some(5), tag: 1)\n"
        "\tMUTABLE VALUE VARIABLE pair: (Maybe OF integer, "
        "integer) = (Some(2), 4)\n"
        "\tMUTABLE VALUE VARIABLE nested: Maybe OF (Maybe "
        "OF integer) = Some(Some(3))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + MATCH holder { CASE Holder { m: "
        "Some(IMMUTABLE REFERENCE n), .. } THEN n, CASE _ "
        "THEN 0 } TO total\n"
        "\t\tBIND total + MATCH pair { CASE (Some(IMMUTABLE "
        "REFERENCE n), IMMUTABLE VALUE other) THEN n + "
        "other, CASE _ THEN 0 } TO total\n"
        "\t\tBIND total + MATCH nested { CASE Some(Some("
        "IMMUTABLE REFERENCE n)) THEN n, CASE _ THEN 0 } "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(holder.m.value_or(0) + MATCH pair { CASE "
        "(Some(IMMUTABLE VALUE n), IMMUTABLE VALUE other) "
        "THEN n + other, CASE _ THEN 0 } + nested.value_or"
        "(None).value_or(0))\n"
        "END FUNCTION main\n",
        0, "14000\n14\n");

    /* A reference field destination and a captured
       mutable reference binding whose slot holds a capture
       cell around the reference cell. */
    expect_both(
        WIDE_HEAD
        "PRIVATE STRUCTURE Link:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD inner: Maybe OF "
        "Wide\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Link\n"
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE n: "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND n + 1 TO n\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\"))\n"
        "\tMUTABLE VALUE VARIABLE link: Link = NEW "
        "Link(inner: w, tag: 1)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + MATCH link.inner { CASE "
        "Some(IMMUTABLE REFERENCE p) THEN p.a + p.h, CASE "
        "None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tMUTABLE REFERENCE VARIABLE r: integer = n\n"
        "\tIMMUTABLE VALUE VARIABLE read_r: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION CAPTURE MUTABLE REFERENCE r () RETURNS "
        "IMMUTABLE VALUE integer THEN r\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tbump(r)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(n)\n"
        "\tprint(read_r())\n"
        "END FUNCTION main\n",
        0, "10000\n3\n1000\n1000\n");

    /* A failing guard after promotion, capture of the
       binding, a whole-payload rebind, and copy
       independence before promotion. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF integer "
        "= m\n"
        "\tprint(MATCH m { CASE Some(IMMUTABLE REFERENCE n) "
        "IF n GREATER THAN 100 THEN 1, CASE Some(IMMUTABLE "
        "VALUE n) THEN n, CASE None THEN 0 })\n"
        "\tIMMUTABLE VALUE VARIABLE after: Maybe OF integer "
        "= m\n"
        "\tMUTABLE VALUE VARIABLE read: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION () "
        "RETURNS IMMUTABLE VALUE integer THEN 0\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(MUTABLE REFERENCE n):\n"
        "\t\t\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "REFERENCE n () RETURNS IMMUTABLE VALUE integer "
        "THEN n TO read\n"
        "\t\t\tBIND 100 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(read())\n"
        "\tprint(after.value_or(0))\n"
        "\tprint(before.value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(1, 7, \"alpha\"))\n"
        "\tIMMUTABLE VALUE VARIABLE wbefore: Maybe OF Wide "
        "= w\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(MUTABLE REFERENCE p):\n"
        "\t\t\tBIND p.a + 10 TO p.a\n"
        "\t\t\tBIND NEW Wide(20, 7, \"beta\") TO p\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).name)\n"
        "\tprint(wbefore.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "END FUNCTION main\n",
        0, "7\n100\n100\n7\n20\nbeta\n1\n");

    /* Eight payload steps at the native bound, for the
       reference walk and the wider take alike, and nine
       steps past it on the shared handler. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF (Maybe OF "
        "(Maybe OF (Maybe OF (Maybe OF (Maybe OF (Maybe OF "
        "(Maybe OF Wide))))))) = "
        "Some(Some(Some(Some(Some(Some(Some(Some(NEW "
        "Wide(3, 7, \"alpha\")))))))))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + MATCH w { CASE "
        "Some(Some(Some(Some(Some(Some(Some(Some(IMMUTABLE "
        "REFERENCE p)))))))) THEN p.a + p.h, CASE _ THEN 0 "
        "} TO total\n"
        "\t\tBIND total + MATCH w { CASE "
        "Some(Some(Some(Some(Some(Some(Some(Some(IMMUTABLE "
        "VALUE p)))))))) THEN p.a, CASE _ THEN 0 } TO "
        "total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(MATCH w { CASE "
        "Some(Some(Some(Some(Some(Some(Some(Some(IMMUTABLE "
        "REFERENCE p)))))))) THEN p.a, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        0, "13000\n3\n");
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF (Maybe OF "
        "(Maybe OF (Maybe OF (Maybe OF (Maybe OF (Maybe OF "
        "(Maybe OF (Maybe OF Wide)))))))) = "
        "Some(Some(Some(Some(Some(Some(Some(Some(Some(NEW "
        "Wide(3, 7, \"alpha\"))))))))))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + MATCH w { CASE "
        "Some(Some(Some(Some(Some(Some(Some(Some(Some(IMMUTABLE "
        "REFERENCE p))))))))) THEN p.a + p.h, CASE _ THEN 0 "
        "} TO total\n"
        "\t\tBIND total + MATCH w { CASE "
        "Some(Some(Some(Some(Some(Some(Some(Some(Some(IMMUTABLE "
        "VALUE p))))))))) THEN p.a, CASE _ THEN 0 } TO "
        "total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(MATCH w { CASE "
        "Some(Some(Some(Some(Some(Some(Some(Some(Some(IMMUTABLE "
        "REFERENCE p))))))))) THEN p.a, CASE _ THEN 0 })\n"
        "END FUNCTION main\n",
        0, "13000\n3\n");

    /* A rebuilt inline payload promotes on every trip
       through the handler, and an index place keeps the
       handler with its exact bounds diagnostic. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(i)\n"
        "\t\tMATCH m:\n"
        "\t\t\tCASE Some(MUTABLE REFERENCE n):\n"
        "\t\t\t\tBIND n + 1 TO n\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tprint(\"none\")\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND total + m.value_or(0) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        0, "500500\n");
    expect_both(
        "PRIVATE FUNCTION set(IMMUTABLE REFERENCE n: "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND 77 TO n\n"
        "END FUNCTION set\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2, 3 END\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tset(xs AT 1)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(xs AT 0)\n"
        "\tprint(xs AT 1)\n"
        "\tprint(xs AT 2)\n"
        "END FUNCTION main\n",
        0, "1\n77\n3\n");
    expect_both(
        "PRIVATE FUNCTION set(IMMUTABLE REFERENCE n: "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\tBIND 77 TO n\n"
        "END FUNCTION set\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2, 3 END\n"
        "\tset(xs AT 5)\n"
        "\tprint(xs AT 0)\n"
        "END FUNCTION main\n",
        1, "");

    /* An error after a mutation through the promoted
       place unwinds with the deferred cleanup observing
       the mutation, exactly as on the VM. */
    expect_both(
        "PRIVATE FUNCTION fail() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tDEFER print(m.value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tMATCH m:\n"
        "\t\t\tCASE Some(MUTABLE REFERENCE n):\n"
        "\t\t\t\tBIND n + 1 TO n\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tprint(\"none\")\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(MUTABLE REFERENCE n):\n"
        "\t\t\tRETURN n DIV 0\n"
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
        1, "1007\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "promoted reference path leaked or double-released "
        "a value");
}
