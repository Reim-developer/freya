#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a reference pattern binding walks an enum
   payload step (LOAD_REFERENCE_PATH with a kind-2 step) to
   promote the payload place to a reference cell, and JIT
   eligibility declined every payload step on that opcode,
   so any function containing a reference pattern binding -
   however hot its loop - stayed on the VM whole, while the
   same loop with a value pattern binding compiled. The
   shared path handler already walks a payload step on the
   mutating side, materializing a private payload slot
   before the promotion writes into it, and the general JIT
   already calls that handler for a stepped reference load,
   so eligibility now admits the payload step for both
   loads and a store through a payload, which has no
   surface form, stays declined. Admitting the step also
   exposes the slotted value_or transfer to a payload slot
   holding the promotion cell: it moved the cell itself
   into the result where the payload belonged, which a
   promoted enumeration returned to a compiled caller
   already reached, so the transfer now reads the retained
   pointee through the shared payload reader and releases
   the cell. The compiled-count bound below fails on the
   declining eligibility and passes once the function
   compiles; the behavior cases pin promotion sharing,
   copy independence before promotion, nested and field
   and tuple steps, a guard that fails after the
   promotion, a captured reference binding, a promoted
   enumeration consumed by a compiled caller, and an
   error after a mutation, on both tiers. */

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
        "reference pattern program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "END STRUCTURE Wide\n"

void test_regression_230_reference_pattern_payload_jit(void) {
    size_t baseline = freya_runtime_live_objects();

    /* The teeth: a hot loop whose only reference shapes are
       scalar and wider payload pattern bindings compiles
       instead of staying on the VM. Per trip the scalar
       payload contributes i and the wider payload i + 7, so
       20000 trips total 2 * 199990000 + 140000. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(i)\n"
        "\t\tBIND total + MATCH m { CASE Some(IMMUTABLE "
        "REFERENCE n) THEN n, CASE None THEN 0 } TO total\n"
        "\t\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(i, 7, \"alpha\"))\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "REFERENCE p) THEN p.a + p.h, CASE None THEN 0 } "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        0, "400120000\n");

    /* Scalar payload promotion: a copy taken before the
       promotion keeps the old payload, a copy taken after
       it shares the place, and a prebuilt enumeration
       matched by reference in a loop reads the promoted
       place every trip. */
    expect_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF integer "
        "= m\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 99 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE after: Maybe OF integer "
        "= m\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 100 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(0))\n"
        "\tprint(after.value_or(0))\n"
        "\tprint(before.value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + MATCH m { CASE Some(IMMUTABLE "
        "REFERENCE n) THEN n, CASE None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        0, "100\n100\n7\n100000\n");

    /* Wider and heap payloads: field mutation and a whole
       payload rebind through the reference, a string and
       an array payload rebind, and a Result failure
       payload, with copy independence before promotion. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF Wide = "
        "Some(NEW Wide(1, 7, \"alpha\"))\n"
        "\tIMMUTABLE VALUE VARIABLE before: Maybe OF Wide "
        "= m\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE w):\n"
        "\t\t\tBIND w.a + 10 TO w.a\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tprint(before.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE w):\n"
        "\t\t\tBIND NEW Wide(20, 7, \"beta\") TO w\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tprint(m.value_or(NEW Wide(0, 0, \"x\")).name)\n"
        "\tMUTABLE VALUE VARIABLE s: Maybe OF string = "
        "Some(\"first\")\n"
        "\tMATCH s:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE t):\n"
        "\t\t\tBIND \"changed\" TO t\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(s.value_or(\"x\"))\n"
        "\tMUTABLE VALUE VARIABLE xs: Maybe OF (ARRAY OF "
        "integer) = Some(ARRAY 1, 2 END)\n"
        "\tMATCH xs:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE ys):\n"
        "\t\t\tBIND ARRAY 9, 9 END TO ys\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(xs.value_or(ARRAY END).sum())\n"
        "\tMUTABLE VALUE VARIABLE r: Result OF integer AND "
        "integer = Failure OF integer AND integer(5)\n"
        "\tMATCH r:\n"
        "\t\tCASE Failure(IMMUTABLE REFERENCE e):\n"
        "\t\t\tBIND e + 1 TO e\n"
        "\t\tEND\n"
        "\t\tCASE Success(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(r.value_or(0))\n"
        "\tprint(MATCH r { CASE Failure(IMMUTABLE VALUE e) "
        "THEN e, CASE Success(IMMUTABLE VALUE v) THEN v })\n"
        "END FUNCTION main\n",
        0, "11\n1\n20\nbeta\nchanged\n18\n0\n6\n");

    /* Steps before the payload: a nested enumeration, a
       structure field holding an enumeration, a tuple
       element holding one, an array element scrutinee, and
       an at-pattern aliasing the whole place beside the
       payload reference. */
    expect_both(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD m: Maybe OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE nested: Maybe OF (Maybe "
        "OF integer) = Some(Some(7))\n"
        "\tMATCH nested:\n"
        "\t\tCASE Some(Some(IMMUTABLE REFERENCE n)):\n"
        "\t\t\tBIND 99 TO n\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(\"miss\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(nested.value_or(None OF integer())"
        ".value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(m: Some(5), tag: 1)\n"
        "\tMATCH holder:\n"
        "\t\tCASE Holder { m: Some(IMMUTABLE REFERENCE n), "
        ".. }:\n"
        "\t\t\tBIND n + 10 TO n\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(\"miss\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(holder.m.value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE pair: (Maybe OF integer, "
        "integer) = (Some(3), 4)\n"
        "\tMATCH pair:\n"
        "\t\tCASE (Some(IMMUTABLE REFERENCE n), IMMUTABLE "
        "VALUE other):\n"
        "\t\t\tBIND n + other TO n\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(\"miss\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(pair.0.value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE items: ARRAY OF (Maybe OF "
        "integer) = ARRAY Some(1), Some(2) END\n"
        "\tMATCH items AT 1:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 20 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint((items AT 0).value_or(0))\n"
        "\tprint((items AT 1).value_or(0))\n"
        "\tMUTABLE VALUE VARIABLE whole: Maybe OF integer = "
        "Some(11)\n"
        "\tMATCH whole:\n"
        "\t\tCASE IMMUTABLE REFERENCE alias @ "
        "Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 12 TO n\n"
        "\t\t\tprint(alias.value_or(0))\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(whole.value_or(0))\n"
        "END FUNCTION main\n",
        0, "99\n15\n7\n1\n20\n12\n12\n");

    /* A guard runs after the bindings, so a failing guard
       still promotes the payload place: a copy taken after
       the match shares later mutations, a copy taken
       before it does not. A closure capturing the reference
       binding keeps naming the place after the arm. */
    expect_both(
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
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 42 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(m.value_or(0))\n"
        "\tprint(after.value_or(0))\n"
        "\tprint(before.value_or(0))\n"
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
        "\tprint(read())\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 100 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(read())\n"
        "\tprint(m.value_or(0))\n"
        "END FUNCTION main\n",
        0, "7\n42\n42\n7\n42\n100\n100\n");

    /* A reference pattern inside a small callee called in
       a loop and inside a helper whose own loop tiers up:
       both shapes compile and keep exact values. */
    expect_both(
        "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE m: Maybe "
        "OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN MATCH m { CASE Some(IMMUTABLE REFERENCE "
        "n) THEN n + 1, CASE None THEN 0 }\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION spin(IMMUTABLE VALUE trips: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(3)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN trips:\n"
        "\t\tBIND total + MATCH m { CASE Some(IMMUTABLE "
        "REFERENCE n) THEN n, CASE None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION spin\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(10)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + bump(m) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(spin(1000))\n"
        "\tprint(m.value_or(0))\n"
        "END FUNCTION main\n",
        0, "11000\n3000\n10\n");

    /* A promoted enumeration returned to a caller whose
       value_or loop compiles: the payload slot holds the
       promotion cell, and the slotted value_or transfer
       must yield the pointee, never the cell. The wider
       form mutates the transferred result without reaching
       back into the enumeration. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION promoted() RETURNS IMMUTABLE VALUE "
        "Maybe OF integer:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "Some(7)\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE n):\n"
        "\t\t\tBIND 99 TO n\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN m\n"
        "END FUNCTION promoted\n"
        "PRIVATE FUNCTION promoted_wide() RETURNS IMMUTABLE "
        "VALUE Maybe OF Wide:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF Wide = "
        "Some(NEW Wide(1, 7, \"alpha\"))\n"
        "\tMATCH m:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE w):\n"
        "\t\t\tBIND 8 TO w.a\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN m\n"
        "END FUNCTION promoted_wide\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE m: Maybe OF integer = "
        "promoted()\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + m.value_or(0) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(m.value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "promoted_wide()\n"
        "\tMUTABLE VALUE VARIABLE result: Wide = "
        "w.value_or(NEW Wide(0, 0, \"x\"))\n"
        "\tBIND 99 TO result.a\n"
        "\tprint(result.a)\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tprint(w.is_some())\n"
        "END FUNCTION main\n",
        0, "99000\n99\n99\n8\ntrue\n");

    /* An error after a mutation through the reference
       unwinds through the deferred cleanup, which observes
       the mutated place, exactly once. */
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

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "reference pattern payload leaked or "
        "double-released a value");
}
