#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a match over a retained wider scrutinee
   copied it into a hidden local on every trip, and the
   VM then copied it again for the pattern tag test: a
   prebuilt Some(Wide) with an array field paid the
   payload slot, the structure field array, and the
   array object twice over in the VM and once in the
   JIT, whose tag fusion already read the borrowed
   slot, even when the arm bound nothing. The compiler
   now borrows the scrutinee place itself - a plain
   local or a field path from one - when no arm has a
   guard and no pattern binds by REFERENCE, because the
   tests and binding loads are pure borrowed walks and
   retained copies and no user code runs between the
   copy point and the chosen arm's bindings. A variant
   test walks with the new ENUM_TAG_PATH opcode and
   reads only the tag, in the VM and natively in the
   JIT on both architectures, so no form of the test
   copies the destination value. A guard, which runs
   user code before the next arm tests again, and a
   REFERENCE binding, which promotes the place it
   names, keep the hidden local and its snapshot
   exactly; bindings from a borrowed place copy with
   LOAD_PATH and never move out of the caller's place.
   The allocation bounds are the teeth: the tag-only,
   field-path, and nested loops below allocated per
   trip before and allocate nothing per trip now, in
   both modes. The behavior cases pin the guard
   snapshot against a mutating alias, binding copy
   independence with shared array storage, arm-body
   rebinding of the scrutinee, a reference field and a
   captured scrutinee, tuple and nested patterns,
   break, continue, and return out of an arm, a walk
   past the native step bound, and the scrutinee live
   and exact after every match. */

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
        "borrowed scrutinee program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF integer\n"   \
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
             "borrowed scrutinee loop allocated %zu "
             "times over 20000 trips (jit=%d): the "
             "scrutinee or tag copy is back",
             delta, jit_enabled);
    /* Compilation and the prebuilt scrutinee allocate a
       bounded handful; one copy per trip is tens of
       thousands. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 1000, message);
}

void test_regression_234_borrowed_scrutinee_tag_path(void) {
    size_t baseline = freya_runtime_live_objects();
    static const char *const tag_only =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2, 3 END AS SHARED ARRAY OF integer))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH w { CASE Some(_) THEN 1, "
        "CASE None THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + w.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY 0 END AS SHARED ARRAY OF integer)).a)\n"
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
        "2 END AS SHARED ARRAY OF integer)), tag: 1)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH holder.m { CASE Some(_) "
        "THEN holder.tag, CASE None THEN 0 } TO total\n"
        "\t\tBIND total + MATCH holder { CASE Holder { "
        "m: Some(_), .. } THEN 1, CASE _ THEN 0 } TO "
        "total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total + holder.m.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY 0 END AS SHARED ARRAY OF integer)).a)\n"
        "END FUNCTION main\n";
    static const char *const nested =
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF (Maybe OF "
        "(Maybe OF (Maybe OF (Maybe OF (Maybe OF (Maybe "
        "OF (Maybe OF (Maybe OF (Maybe OF (Maybe OF "
        "Wide)))))))))) = Some(Some(Some(Some(Some(Some("
        "Some(Some(Some(Some(Some(NEW Wide(6, 7, "
        "\"alpha\", ARRAY 9 END AS SHARED ARRAY OF integer))))))))))))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + MATCH w { CASE Some(Some(Some("
        "Some(Some(Some(Some(Some(Some(Some(Some("
        "Wide { a: IMMUTABLE VALUE a, .. }))))))))))) "
        "THEN a, CASE _ THEN 0 } TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";

    expect_no_per_trip_allocations(tag_only, "20003\n", 1);
    expect_no_per_trip_allocations(tag_only, "20003\n", 0);
    expect_no_per_trip_allocations(field_path, "40005\n", 1);
    expect_no_per_trip_allocations(field_path, "40005\n", 0);
    expect_no_per_trip_allocations(nested, "120000\n", 1);
    expect_no_per_trip_allocations(nested, "120000\n", 0);

    /* A guard that mutates the scrutinee through an
       alias and fails: the next arm still tests the
       snapshot the hidden local took, while the binding
       itself is rebased to None for later reads. */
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
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1, 2 END AS SHARED ARRAY OF integer))\n"
        "\tMUTABLE REFERENCE VARIABLE alias: Maybe OF Wide "
        "= w\n"
        "\tprint(MATCH w { CASE Some(_) IF flip(alias) "
        "THEN 1, CASE Some(IMMUTABLE VALUE p) THEN p.a, "
        "CASE None THEN 0 })\n"
        "\tprint(w.value_or(NEW Wide(9, 0, \"x\", ARRAY 0 "
        "END AS SHARED ARRAY OF integer)).a)\n"
        "END FUNCTION main\n",
        0, "3\n9\n");

    /* Binding copy independence with a shared array
       field, and rebinding the scrutinee inside the
       arm after the binding copy is stored. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE v: Maybe OF Wide = "
        "Some(NEW Wide(4, 8, \"beta\", ARRAY 5, 6 END AS SHARED ARRAY OF integer))\n"
        "\tMATCH v:\n"
        "\t\tCASE Some(MUTABLE VALUE p):\n"
        "\t\t\tBIND 99 TO p.a\n"
        "\t\t\tBIND 77 TO p.items AT 0\n"
        "\t\t\tprint(p.a)\n"
        "\t\t\tprint(v.value_or(NEW Wide(0, 0, \"x\", "
        "ARRAY 0 END AS SHARED ARRAY OF integer)).a)\n"
        "\t\t\tprint(v.value_or(NEW Wide(0, 0, \"x\", "
        "ARRAY 0 END AS SHARED ARRAY OF integer)).items AT 0)\n"
        "\t\t\tBIND None TO v\n"
        "\t\t\tprint(p.a + p.items AT 0)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(v.value_or(NEW Wide(9, 0, \"x\", ARRAY 0 "
        "END AS SHARED ARRAY OF integer)).a)\n"
        "END FUNCTION main\n",
        0, "99\n4\n77\n176\n9\n");

    /* A reference field scrutinee, a REFERENCE binding
       over the same place, nested and tuple patterns,
       and the None arm after a failing first test. */
    expect_both(
        WIDE_HEAD
        "PRIVATE STRUCTURE Link:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD inner: Maybe OF "
        "Wide\n"
        "\tPUBLIC MUTABLE VALUE FIELD tag: integer\n"
        "END STRUCTURE Link\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1 END AS SHARED ARRAY OF integer))\n"
        "\tIMMUTABLE VALUE VARIABLE link: Link = NEW "
        "Link(inner: w, tag: 1)\n"
        "\tprint(MATCH link.inner { CASE Some(IMMUTABLE "
        "VALUE p) THEN p.a + link.tag, CASE None THEN "
        "0 })\n"
        "\tprint(MATCH w { CASE Some(IMMUTABLE REFERENCE "
        "p) THEN p.a, CASE None THEN 0 })\n"
        "\tBIND None TO w\n"
        "\tprint(MATCH link.inner { CASE Some(_) THEN 1, "
        "CASE None THEN 0 })\n"
        "\tMUTABLE VALUE VARIABLE nested: Maybe OF (Maybe "
        "OF Wide) = Some(Some(NEW Wide(6, 7, \"alpha\", "
        "ARRAY 9 END AS SHARED ARRAY OF integer)))\n"
        "\tprint(MATCH nested { CASE Some(Some(IMMUTABLE "
        "VALUE p)) THEN p.a, CASE Some(None) THEN 1, "
        "CASE None THEN 0 })\n"
        "\tprint(MATCH nested { CASE Some(None) THEN 1, "
        "CASE Some(Some(_)) THEN 2, CASE None THEN 0 })\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (Maybe OF Wide, "
        "integer) = (Some(NEW Wide(8, 7, \"alpha\", ARRAY "
        "1 END AS SHARED ARRAY OF integer)), 2)\n"
        "\tprint(MATCH pair { CASE (Some(IMMUTABLE VALUE "
        "p), IMMUTABLE VALUE other) THEN p.a + other, "
        "CASE _ THEN 0 })\n"
        "\tprint(MATCH pair { CASE (None, _) THEN 1, "
        "CASE (Some(_), _) THEN 2 })\n"
        "END FUNCTION main\n",
        0, "4\n3\n0\n6\n2\n10\n2\n");

    /* A captured scrutinee read through a closure after
       each rebind, and break, continue, and return out
       of a borrowed arm with the scrutinee live after. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION pick(MUTABLE VALUE w: Maybe OF "
        "Wide) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMATCH w:\n"
        "\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\tRETURN p.a\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tRETURN 0\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE w: Maybe OF Wide = "
        "Some(NEW Wide(3, 7, \"alpha\", ARRAY 1 END AS SHARED ARRAY OF integer))\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() "
        "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
        "FUNCTION CAPTURE MUTABLE VALUE w () RETURNS "
        "IMMUTABLE VALUE integer THEN MATCH w { CASE "
        "Some(IMMUTABLE VALUE p) THEN p.a, CASE None "
        "THEN 0 }\n"
        "\tprint(read())\n"
        "\tBIND Some(NEW Wide(7, 7, \"alpha\", ARRAY 2 "
        "END AS SHARED ARRAY OF integer)) TO w\n"
        "\tprint(read())\n"
        "\tBIND None TO w\n"
        "\tprint(read())\n"
        "\tMUTABLE VALUE VARIABLE m: Maybe OF Wide = "
        "Some(NEW Wide(5, 7, \"alpha\", ARRAY 1 END AS SHARED ARRAY OF integer))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10:\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tMATCH m:\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE p):\n"
        "\t\t\t\tIF p.a EQUAL 5:\n"
        "\t\t\t\t\tBIND total + p.a TO total\n"
        "\t\t\t\t\tCONTINUE\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tBREAK\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND total + 100 TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(pick(m) + m.value_or(NEW Wide(0, 0, "
        "\"x\", ARRAY 0 END AS SHARED ARRAY OF integer)).a)\n"
        "END FUNCTION main\n",
        0, "3\n7\n0\n50\n10\n");

    /* Literal, range, and string tests inside a wider
       scrutinee, an inline-payload field tag, and an
       at binding beside its sub-binding. */
    expect_both(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD m: Maybe OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(m: Some(5), label: \"freya\")\n"
        "\tprint(MATCH holder { CASE Holder { m: "
        "Some(5), label: \"freya\" } THEN 1, CASE _ THEN "
        "0 })\n"
        "\tprint(MATCH holder.m { CASE Some(0..10) THEN "
        "2, CASE _ THEN 0 })\n"
        "\tprint(MATCH holder.m { CASE Some(IMMUTABLE "
        "VALUE whole @ 5) THEN whole, CASE _ THEN 0 })\n"
        "\tprint(holder.m.value_or(0))\n"
        "END FUNCTION main\n",
        0, "1\n2\n5\n5\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "borrowed scrutinee match leaked or freed a "
        "live object");
}
