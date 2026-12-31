#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a wider IMMUTABLE VALUE pattern binding
   copied its place out of the borrowed scrutinee even
   when the arm only read its fields, and a guard forced
   the scrutinee into a hidden snapshot copy before the
   binding copied it again: a prebuilt Some(Wide) with an
   array field paid the structure field array and the
   array object once per trip in a field-only arm and
   twice per trip under a guard, in the VM and in the
   JIT. The borrow scan now proves an arm stable - no
   call, trait dispatch, identity test, or
   reference-context use runs in the guard or the arm,
   assignments only rebind plain value locals other than
   the scrutinee root and the binding, and the binding
   is only read through field and index paths - and such
   a binding aliases the scrutinee place itself, each
   field read walking it with LOAD_PATH, while a stable
   guard borrows the scrutinee place instead of
   snapshotting it. A guard or arm that calls user code,
   rebinds the scrutinee, stores through a reference
   alias, captures or whole-reads the binding, or shadows
   it keeps the snapshot and the copy exactly. The
   allocation bounds are the teeth: the field-only,
   guarded, guard-failing, field-path, and statement
   loops below allocated per trip before and allocate
   nothing per trip now, in both modes. The behavior
   cases pin the snapshot against a mutating guard and
   a mutating arm call, copy independence under a
   reference argument and a capture, rebinding the
   scrutinee and storing through its alias inside the
   arm, an at binding beside its sub-binding, two aliased
   bindings, a nested match over a binding field, a
   shadowing declaration, break, continue, and return
   out of a guarded arm, an index bounds error through
   the aliased place, and the scrutinee live and exact
   after every match. */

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
        "borrowed pattern field program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"   \
    "END STRUCTURE Wide\n"

static void expect_no_per_trip_allocations(const char *source,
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
             "borrowed pattern field loop allocated %zu "
             "times over 20000 trips (jit=%d): the "
             "binding or snapshot copy is back",
             delta, jit_enabled);
    /* Compilation and the prebuilt scrutinee allocate a
       bounded handful; one copy per trip is tens of
       thousands. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 1000, message);
}

void test_regression_235_borrowed_pattern_field_reads(void) {
    size_t baseline = freya_runtime_live_objects();
    static const char *const field_only =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2, 3 END))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "VALUE p) THEN p.a + p.items AT 1, CASE None "
        "THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + w.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY 0 END)).a)\n"
        "END FUNCTION main\n";
    static const char *const guarded =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2, 3 END))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "VALUE p) IF p.a GREATER THAN 0 THEN p.a, CASE "
        "_ THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + w.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY 0 END)).a)\n"
        "END FUNCTION main\n";
    static const char *const guard_fails =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2, 3 END))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH w { CASE Some(IMMUTABLE "
        "VALUE p) IF p.a GREATER THAN 100 THEN 1, CASE "
        "Some(IMMUTABLE VALUE q) THEN q.a + q.h, CASE "
        "None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    static const char *const field_path =
        WIDE_HEAD
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD m: Maybe OF Wide\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(m: Some(NEW Wide(5, 7, \"alpha\", ARRAY 1, "
        "2 END)), tag: 2)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH holder.m { CASE "
        "Some(IMMUTABLE VALUE p) IF p.h EQUAL 7 THEN "
        "p.a + holder.tag, CASE _ THEN 0 } TO total\n"
        "\t\tBIND total + MATCH holder { CASE Holder { "
        "m: Some(IMMUTABLE VALUE q), .. } THEN q.a, CASE "
        "_ THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + holder.m.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY 0 END)).a)\n"
        "END FUNCTION main\n";
    static const char *const statement_arm =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2, 3 END))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMATCH w:\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE p) IF p.a "
        "GREATER THAN 0:\n"
        "\t\t\t\tIF p.h EQUAL 7:\n"
        "\t\t\t\t\tBIND total + p.a TO total\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\t\tCASE _:\n"
        "\t\t\t\tBIND total + 100 TO total\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";

    expect_no_per_trip_allocations(field_only, "100003\n", 1);
    expect_no_per_trip_allocations(field_only, "100003\n", 0);
    expect_no_per_trip_allocations(guarded, "60003\n", 1);
    expect_no_per_trip_allocations(guarded, "60003\n", 0);
    expect_no_per_trip_allocations(guard_fails, "200000\n", 1);
    expect_no_per_trip_allocations(guard_fails, "200000\n", 0);
    expect_no_per_trip_allocations(field_path, "240005\n", 1);
    expect_no_per_trip_allocations(field_path, "240005\n", 0);
    expect_no_per_trip_allocations(statement_arm, "60000\n", 1);
    expect_no_per_trip_allocations(statement_arm, "60000\n", 0);

    /* A guard that mutates the scrutinee through an
       alias and fails, and an arm call that mutates it
       before the binding read: both keep the snapshot
       and the binding copy, so the reads see the value
       the match started with. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION flip(MUTABLE REFERENCE m: Maybe "
        "OF Wide) RETURNS IMMUTABLE VALUE boolean:\n"
        "\tBIND None TO m\n"
        "\tRETURN FALSE\n"
        "END FUNCTION flip\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2 END))\n"
        "\tMUTABLE REFERENCE VARIABLE alias: Maybe OF Wide "
        "= w\n"
        "\tprint(MATCH w { CASE Some(_) IF flip(alias) "
        "THEN 1, CASE Some(IMMUTABLE VALUE p) THEN p.a, "
        "CASE None THEN 0 })\n"
        "\tprint(w.value_or(NEW Wide(9, 0, \"x\", ARRAY 0 "
        "END)).a)\n"
        "\tBIND Some(NEW Wide(4, 8, \"beta\", ARRAY 5, 6 "
        "END)) TO w\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tMUTABLE VALUE VARIABLE ignored: boolean = "
        "flip(alias)\n"
        "\t\t\tprint(p.a + p.items AT 1)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(w.value_or(NEW Wide(9, 0, \"x\", ARRAY 0 "
        "END)).a)\n"
        "END FUNCTION main\n",
        0, "3\n9\n10\n9\n");

    /* Rebinding the scrutinee, storing through its
       reference alias, and shadowing the binding inside
       the arm: the binding copy is taken before the arm
       runs and reads exactly as before. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1 END))\n"
        "\tMUTABLE REFERENCE VARIABLE alias: Maybe OF Wide "
        "= w\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tBIND None TO alias\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(w.value_or(NEW Wide(9, 0, \"x\", ARRAY 0 "
        "END)).a)\n"
        "\tBIND Some(NEW Wide(4, 8, \"beta\", ARRAY 5 "
        "END)) TO w\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tBIND None TO w\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tBIND Some(NEW Wide(6, 9, \"gamma\", ARRAY 7 "
        "END)) TO w\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tIF TRUE:\n"
        "\t\t\t\tIMMUTABLE VALUE SHADOW VARIABLE p: "
        "integer = 9\n"
        "\t\t\t\tprint(p)\n"
        "\t\t\tEND\n"
        "\t\t\tprint(p.a)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "3\n9\n4\n9\n6\n");

    /* A whole read, a reference argument over a mutable
       binding, and a capture keep the copy: mutation
       through the reference and a later scrutinee rebind
       are never observed through the binding, and the
       capture reads its own copy. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION take(MUTABLE REFERENCE q: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tBIND 99 TO q.a\n"
        "\tRETURN q.a\n"
        "END FUNCTION take\n"
        "PRIVATE FUNCTION whole(IMMUTABLE VALUE q: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN q.a + q.h\n"
        "END FUNCTION whole\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(4, 8, \"beta\", ARRAY 5, 6 END))\n"
        "\tprint(MATCH w { CASE Some(IMMUTABLE VALUE p) "
        "THEN whole(p), CASE None THEN 0 })\n"
        "\tprint(MATCH w { CASE Some(MUTABLE VALUE p) "
        "THEN take(p), CASE None THEN 0 })\n"
        "\tprint(w.value_or(NEW Wide(9, 0, \"x\", ARRAY 0 "
        "END)).a)\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tIMMUTABLE VALUE VARIABLE read: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION CAPTURE IMMUTABLE VALUE p () RETURNS "
        "IMMUTABLE VALUE integer THEN p.a\n"
        "\t\t\tBIND None TO w\n"
        "\t\t\tprint(read())\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        0, "12\n99\n4\n4\n");

    /* An at binding beside its sub-binding, two aliased
       bindings in one arm, and a nested match over a
       binding field read the borrowed place in place. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(4, 8, \"beta\", ARRAY 5, 6 END))\n"
        "\tprint(MATCH w { CASE Some(IMMUTABLE VALUE "
        "whole @ Wide { a: IMMUTABLE VALUE x, .. }) THEN "
        "whole.a + x + whole.items AT 1, CASE None THEN "
        "0 })\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (Maybe OF Wide, "
        "Maybe OF Wide) = (Some(NEW Wide(8, 7, \"a\", "
        "ARRAY 1 END)), Some(NEW Wide(9, 7, \"b\", ARRAY "
        "2 END)))\n"
        "\tprint(MATCH pair { CASE (Some(IMMUTABLE VALUE "
        "p), Some(IMMUTABLE VALUE q)) IF p.a LESS THAN "
        "q.a THEN p.a + q.a, CASE _ THEN 0 })\n"
        "\tprint(MATCH w { CASE Some(IMMUTABLE VALUE p) "
        "THEN MATCH p.h { CASE 8 THEN p.a, CASE _ THEN "
        "0 }, CASE None THEN 0 })\n"
        "\tprint(w.value_or(NEW Wide(9, 0, \"x\", ARRAY 0 "
        "END)).a)\n"
        "END FUNCTION main\n",
        0, "14\n17\n4\n4\n");

    /* Break, continue, and return out of a guarded
       aliased arm, with the scrutinee live after. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION pick(MUTABLE VALUE w: Maybe OF "
        "Wide) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p) IF p.a GREATER "
        "THAN 0:\n"
        "\t\t\tRETURN p.a\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tRETURN 0\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF Wide = "
        "Some(NEW Wide(5, 7, \"alpha\", ARRAY 1 END))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tMATCH m:\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE p) IF p.a "
        "EQUAL 5:\n"
        "\t\t\t\tBIND total + p.a TO total\n"
        "\t\t\t\tCONTINUE\n"
        "\t\t\tEND\n"
        "\t\t\tCASE _:\n"
        "\t\t\t\tBREAK\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND total + 100 TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(pick(m) + m.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY 0 END)).a)\n"
        "END FUNCTION main\n",
        0, "50\n10\n");

    /* An index bounds error through the aliased place
       reports the same diagnostic in both modes. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2, 3 "
        "END))\n"
        "\tprint(MATCH w { CASE Some(IMMUTABLE VALUE p) "
        "THEN p.items AT 99, CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        1, "");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "borrowed pattern field match leaked or freed a "
        "live object");
}
