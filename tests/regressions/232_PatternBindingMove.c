#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: binding a wider pattern payload copied it
   even though the match scrutinee already sits in a
   hidden local the compiler owns outright. A rebuilt
   Some(Wide) loop paid the structure field array, the
   enumeration payload slot, and then a second field
   array copying the payload into the pattern binding,
   in the value form and in the read-only REFERENCE form
   whose promotion the compiler elides. The binding now
   moves out of the hidden scrutinee with TAKE_PATH:
   the payload slot is left void, the scrutinee release
   pools only the slot, and the binding owns the field
   array the construction allocated. The move is proven
   per arm: the scrutinee compiles to a value (not a
   reference place, unless promotion elision already
   proved that), the arm has no guard whose failure
   would need the scrutinee intact for the next arm,
   and the arm bindings name pairwise disjoint places,
   so no binding moves a place another binding reads.
   A final or intermediate place reached through a
   reference or capture cell, an inline payload, and an
   index step keep the retained copy exactly as
   LOAD_PATH made it, so a promoted payload, a reference
   field, and a scrutinee still live after the match
   observe no difference. The allocation bounds are the
   teeth: each hot loop allocated three times per trip
   on the JIT before (field array, payload slot, binding
   copy) and allocates twice per trip now. The VM has no
   borrowed tag test, so its pattern test retains a
   scrutinee copy (slot and field array) beside the same
   two: five per trip before, four now. The same move
   covers the other wider value bindings out of a private
   hidden local: a destructuring element, a select result,
   and an iterator option payload. Platforms without a JIT
   run the VM path even with the JIT enabled, so the bound
   follows FREYA_JIT_SUPPORTED, not the flag alone. */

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
        "pattern binding move program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "END STRUCTURE Wide\n"

static void expect_two_allocations_per_trip(const char *source,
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
             "wider binding loop allocated %zu "
             "times over 20000 trips (jit=%d): the "
             "binding copy is back",
             delta, jit_enabled);
    /* Two per trip remain on the JIT: the structure
       field array and the enumeration payload slot (or,
       for the prebuilt scrutinee, the hidden copy's slot
       and field array). The VM pattern test adds its
       retained scrutinee copy, two more. The copying
       binding made one more than either bound. */
    TEST_ASSERT_TRUE_MESSAGE(
        delta < (jit_enabled && FREYA_JIT_SUPPORTED ? 50000
                                                    : 90000),
        message);
}

void test_regression_232_pattern_binding_move(void) {
    size_t baseline = freya_runtime_live_objects();
    static const char *const value_rebuild =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(i, 7, \"alpha\"))\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "VALUE p) THEN p.a + p.h, CASE None THEN 0 } "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    static const char *const reference_rebuild =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(i, 7, \"alpha\"))\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "REFERENCE p) THEN p.a + p.h, CASE None THEN 0 } "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    static const char *const temporary =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH Some(NEW Wide(i, 7, "
        "\"alpha\")) { CASE Some(IMMUTABLE VALUE p) "
        "THEN p.a + p.h, CASE None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    static const char *const prebuilt_live =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\"))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "VALUE p) THEN p.a + p.h, CASE None THEN 0 } "
        "TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + w.value_or(NEW Wide(0, 0, "
        "\"x\")).a)\n"
        "END FUNCTION main\n";

    expect_two_allocations_per_trip(value_rebuild,
                                    "200130000\n", 1);
    expect_two_allocations_per_trip(value_rebuild,
                                    "200130000\n", 0);
    expect_two_allocations_per_trip(reference_rebuild,
                                    "200130000\n", 1);
    expect_two_allocations_per_trip(reference_rebuild,
                                    "200130000\n", 0);
    expect_two_allocations_per_trip(temporary,
                                    "200130000\n", 1);
    expect_two_allocations_per_trip(temporary,
                                    "200130000\n", 0);
    expect_two_allocations_per_trip(prebuilt_live,
                                    "200003\n", 1);
    expect_two_allocations_per_trip(prebuilt_live,
                                    "200003\n", 0);

    /* Disjoint wider bindings in one arm each move: two
       structure fields, a tuple of a payload and a
       structure, and a nested payload. Mutating a moved
       binding never reaches the scrutinee binding, which
       stays live and exact after the match. */
    expect_both(
        WIDE_HEAD
        "PRIVATE STRUCTURE Pair2:\n"
        "\tPUBLIC MUTABLE VALUE FIELD left: Wide\n"
        "\tPUBLIC MUTABLE VALUE FIELD right: Wide\n"
        "END STRUCTURE Pair2\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE pair: Pair2 = NEW "
        "Pair2(NEW Wide(1, 2, \"a\"), NEW Wide(3, 4, "
        "\"b\"))\n"
        "\tprint(MATCH pair { CASE Pair2 { left: "
        "IMMUTABLE VALUE l, right: IMMUTABLE VALUE r } "
        "THEN l.a + l.h + r.a + r.h })\n"
        "\tprint(pair.left.a + pair.right.a)\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(5, 6, \"c\"))\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(MUTABLE VALUE p):\n"
        "\t\t\tBIND 99 TO p.a\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tMUTABLE VALUE VARIABLE nested: Maybe OF (Maybe "
        "OF Wide) = Some(Some(NEW Wide(7, 8, \"d\")))\n"
        "\tprint(MATCH nested { CASE Some(Some(IMMUTABLE "
        "VALUE p)) THEN p.a + p.h, CASE _ THEN 0 })\n"
        "\tMUTABLE VALUE VARIABLE both: (Maybe OF Wide, "
        "Wide) = (Some(NEW Wide(9, 1, \"e\")), NEW "
        "Wide(2, 3, \"f\"))\n"
        "\tprint(MATCH both { CASE (Some(IMMUTABLE VALUE "
        "p), IMMUTABLE VALUE q) THEN p.a + q.a, CASE _ "
        "THEN 0 })\n"
        "\tprint(both.1.a)\n"
        "END FUNCTION main\n",
        0, "10\n4\n99\n5\n15\n11\n2\n");

    /* A guard that fails after the binding would need
       the scrutinee intact for the next arm, an at
       binding overlaps its sub-binding, and a whole
       scrutinee binding moves only when it stands
       alone: each keeps its exact value. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(5, 6, \"c\"))\n"
        "\tprint(MATCH w { CASE Some(IMMUTABLE VALUE p) "
        "IF p.a GREATER THAN 100 THEN 1, CASE "
        "Some(IMMUTABLE VALUE p) THEN p.a + p.h, CASE "
        "None THEN 0 })\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tprint(MATCH w { CASE IMMUTABLE VALUE whole @ "
        "Some(IMMUTABLE VALUE p) THEN whole.value_or(NEW "
        "Wide(0, 0, \"x\")).a + p.h, CASE None THEN 0 })\n"
        "\tprint(MATCH w { CASE IMMUTABLE VALUE whole "
        "THEN whole.value_or(NEW Wide(0, 0, \"x\")).a })\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).h)\n"
        "END FUNCTION main\n",
        0, "11\n5\n11\n5\n6\n");

    /* A promoted payload and reference fields name
       shared places: the binding copies exactly as
       before, mutation through the copy stays private,
       and mutation through the promoted place still
       reaches every alias taken after the promotion. */
    expect_both(
        WIDE_HEAD
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD inner: Maybe "
        "OF Wide\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD direct: Wide\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(5, 6, \"c\"))\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE REFERENCE p):\n"
        "\t\t\tBIND 50 TO p.a\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE after: Maybe OF Wide "
        "= w\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(MUTABLE VALUE p):\n"
        "\t\t\tBIND 99 TO p.a\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(w.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tprint(after.value_or(NEW Wide(0, 0, \"x\")).a)\n"
        "\tMUTABLE VALUE VARIABLE seed: Wide = NEW "
        "Wide(7, 8, \"d\")\n"
        "\tMUTABLE VALUE VARIABLE maybe: Maybe OF Wide = "
        "Some(seed)\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(inner: maybe, direct: seed)\n"
        "\tprint(MATCH holder { CASE Holder { inner: "
        "Some(IMMUTABLE VALUE p), .. } THEN p.a, CASE _ "
        "THEN 0 })\n"
        "\tprint(MATCH holder { CASE Holder { direct: "
        "IMMUTABLE VALUE p, .. } THEN p.h })\n"
        "\tBIND 70 TO seed.a\n"
        "\tprint(holder.direct.a)\n"
        "\tprint(holder.inner.value_or(NEW Wide(0, 0, "
        "\"x\")).a)\n"
        "END FUNCTION main\n",
        0, "99\n50\n50\n7\n8\n70\n7\n");

    /* A captured moved binding, a binding returned from
       the arm, a deferred cleanup, and an error in the
       arm unwind with the moved value owned exactly
       once. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION pick(IMMUTABLE VALUE flag: "
        "boolean) RETURNS IMMUTABLE VALUE Wide:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(5, 6, \"c\"))\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tRETURN p\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tRETURN NEW Wide(0, 0, \"x\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN NEW Wide(1, 1, \"y\")\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(pick(TRUE).a)\n"
        "\tMUTABLE VALUE VARIABLE read: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION () RETURNS IMMUTABLE VALUE integer "
        "THEN 0\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(9, 1, \"e\"))\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(MUTABLE VALUE p):\n"
        "\t\t\tBIND ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE p () RETURNS IMMUTABLE VALUE integer "
        "THEN p.a TO read\n"
        "\t\t\tBIND 12 TO p.a\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(read())\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tDEFER print(total)\n"
        "\tMUTABLE VALUE VARIABLE bad: Maybe OF Wide = "
        "Some(NEW Wide(3, 4, \"f\"))\n"
        "\tBIND MATCH bad { CASE Some(IMMUTABLE VALUE p) "
        "THEN p.a DIV 0, CASE None THEN 0 } TO total\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        1, "5\n12\n0\n");

    /* The same move for the other private hidden locals:
       a destructuring element, an iterator option payload,
       and a select result. A reference destructuring keeps
       the initializer a place, so its value element still
       copies and the pair stays live and mutable. */
    expect_two_allocations_per_trip(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tVARIABLE (IMMUTABLE VALUE p: Wide, "
        "IMMUTABLE VALUE q: integer) = "
        "(NEW Wide(i, 7, \"alpha\"), 1)\n"
        "\t\tBIND total + p.a + p.h + q TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "200150000\n", 1);
    expect_both(
        WIDE_HEAD
        "PRIVATE GENERATOR FUNCTION gen() RETURNS "
        "IMMUTABLE VALUE Iterator OF Wide:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tYIELD NEW Wide(i, 7, \"alpha\")\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION gen\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tFOR MUTABLE VALUE w: Wide IN gen():\n"
        "\t\tBIND w.a + 100 TO w.a\n"
        "\t\tprint(w.a + w.h)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE pair: (Wide, Wide) = "
        "(NEW Wide(1, 7, \"alpha\"), "
        "NEW Wide(2, 8, \"beta\"))\n"
        "\tVARIABLE (IMMUTABLE REFERENCE p: Wide, "
        "IMMUTABLE VALUE q: Wide) = pair\n"
        "\tprint(p.a + q.a)\n"
        "\tBIND NEW Wide(9, 7, \"gamma\") TO pair.0\n"
        "\tprint(p.a)\n"
        "\tprint(pair.1.a)\n"
        "\tIMMUTABLE VALUE VARIABLE jobs: Channel OF Wide "
        "= NEW Channel OF Wide(capacity: unbounded)\n"
        "\tjobs.send(NEW Wide(40, 2, \"delta\"))\n"
        "\tSELECT:\n"
        "\t\tCASE IMMUTABLE VALUE value = jobs.recv():\n"
        "\t\t\tprint(MATCH value { CASE Some(IMMUTABLE "
        "VALUE r) THEN r.a + r.h, CASE None THEN 0 })\n"
        "\t\tEND\n"
        "\t\tCASE AFTER(2000):\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "107\n108\n109\n3\n9\n2\n42\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "pattern binding move leaked or double-released "
        "a value");
}
