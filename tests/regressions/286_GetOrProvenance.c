#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the provenance scan had no case for the
   map get_or probe or select, so the generic stack
   effect left the map receiver entry as the result and
   a get_or result named no candidate at all: a closure
   or dynamic value read with get_or guard-missed into
   the shared helper on every call, present key or
   absent. The probe now carries the stored element
   entry and the select merges it with the default, so
   the call site guards for both. The guards remain the
   authority: a stored value swapped for a closure no
   filling named guard-misses with exact results and
   swapping back hits again, a default that mutates the
   map cannot change the probed answer, an error in the
   default propagates for a present key, and error,
   defer, and alias writeback inside the spliced body
   match the VM exactly. The native call count is the
   teeth: the hot loops enter a native frame per call
   without the merge and do not with it. */

static void expect_matches_vm(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static void expect_hot(const char *label, const char *source,
                       const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    char message[128];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "get_or result was not spliced");
    /* Without the merge the hot loop alone enters one
       native frame per iteration, past twenty thousand. */
    snprintf(message, sizeof message,
             "%s: hot call still entered native frames: "
             "%zu calls",
             label, jit.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 2000,
                             message);
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
    (void)label;
    (void)message;
#endif
}

static void expect_error_matches_vm(const char *source,
                                    const char *expected,
                                    const char *needle) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics, needle), jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

#define FN_TYPE                                                        \
    "Function(IMMUTABLE VALUE integer) RETURNS "                       \
    "IMMUTABLE VALUE integer"

static const char *HOT_HIT_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO (" FN_TYPE
    ") = Map OF string TO (" FN_TYPE ") { \"hot\": "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x * 3 + 1, "
    "\"cold\": ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x + 100 }\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: " FN_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x + 7\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + m.get_or(\"hot\", fallback)(i % 97) "
    "TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *HOT_MISS_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO (" FN_TYPE
    ") = Map OF string TO (" FN_TYPE ") { \"hot\": "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x * 3 + 1 }\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: " FN_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x + 7\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + m.get(\"absent\").value_or(fallback)"
    "(i % 97) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *HOT_ALTERNATING_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF integer TO (" FN_TYPE
    ") = Map OF integer TO (" FN_TYPE ") { 1: "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x * 3 + 1 }\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: " FN_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x + 7\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + m.get_or(i % 2 + 1, fallback)"
    "(i % 97) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *HOT_DYNAMIC_SOURCE =
    "PRIVATE TRAIT Bump:\n"
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
    "RETURNS IMMUTABLE VALUE integer\n"
    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
    "RETURNS IMMUTABLE VALUE integer\n"
    "END TRAIT Bump\n"
    "PRIVATE STRUCTURE S1:\n"
    "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
    "END STRUCTURE S1\n"
    "IMPLEMENT Bump FOR S1:\n"
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND SELF.n + 1 TO SELF.n\n"
    "\t\tRETURN SELF.n\n"
    "\tEND FUNCTION bump\n"
    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S1) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tRETURN SELF.n\n"
    "\tEND FUNCTION get\n"
    "END IMPLEMENT S1\n"
    "PRIVATE STRUCTURE S2:\n"
    "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
    "END STRUCTURE S2\n"
    "IMPLEMENT Bump FOR S2:\n"
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S2) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND SELF.n + 2 TO SELF.n\n"
    "\t\tRETURN SELF.n\n"
    "\tEND FUNCTION bump\n"
    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S2) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tRETURN SELF.n\n"
    "\tEND FUNCTION get\n"
    "END IMPLEMENT S2\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO "
    "(SHARED DYNAMIC Bump) = Map OF string TO "
    "(SHARED DYNAMIC Bump) { \"hot\": NEW S1(n: 0) AS "
    "SHARED DYNAMIC Bump }\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: SHARED DYNAMIC "
    "Bump = NEW S2(n: 0) AS SHARED DYNAMIC Bump\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE hit: SHARED DYNAMIC Bump "
    "= m.get_or(\"hot\", fallback)\n"
    "\t\tBIND hit.bump() TO total\n"
    "\t\tMUTABLE VALUE VARIABLE miss: SHARED DYNAMIC Bump "
    "= m.get_or(\"absent\", fallback)\n"
    "\t\tBIND total + miss.bump() TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(fallback.get())\n"
    "END FUNCTION main\n";

/* A stored closure swapped for one no filling named,
   a default that mutates the map after the probe, a
   nested get_or default, and a factory returning a
   get_or result: exact results on every path. */
static const char *EXACT_SOURCE =
    "PRIVATE FUNCTION pick(IMMUTABLE VALUE m: SHARED Map "
    "OF string TO (" FN_TYPE "), IMMUTABLE VALUE key: "
    "string, IMMUTABLE VALUE fallback: " FN_TYPE
    ") RETURNS IMMUTABLE VALUE " FN_TYPE ":\n"
    "\tRETURN m.get_or(key, fallback)\n"
    "END FUNCTION pick\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: SHARED Map OF string TO ("
    FN_TYPE ") = Map OF string TO (" FN_TYPE ") "
    "{ \"hot\": ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x * 3 + 1 } AS SHARED Map OF string TO (" FN_TYPE ")\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: " FN_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x + 7\n"
    "\tprint(m.get_or(\"hot\", fallback)(10))\n"
    "\tprint(m.get_or(\"absent\", fallback)(10))\n"
    "\tm.insert(\"hot\", ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE x: integer) RETURNS IMMUTABLE VALUE integer "
    "THEN x + 1000)\n"
    "\tprint(m.get_or(\"hot\", fallback)(10))\n"
    "\tprint(pick(m, \"hot\", fallback)(1))\n"
    "\tprint(pick(m, \"absent\", fallback)(1))\n"
    "\tprint(m.get_or(\"absent\", m.get_or(\"hot\", "
    "fallback))(2))\n"
    "\tprint(m.get_or(\"nope\", m.get_or(\"gone\", "
    "fallback))(2))\n"
    "END FUNCTION main\n";

/* The default evaluates after the probe and whether or
   not the key is present; its mutation cannot change
   the probed answer, and defer inside the stored
   closure runs on the spliced path. */
static const char *ORDER_SOURCE =
    "PRIVATE FUNCTION side(IMMUTABLE VALUE m: SHARED Map "
    "OF string TO (" FN_TYPE ")) RETURNS IMMUTABLE VALUE "
    FN_TYPE ":\n"
    "\tprint(\"default\")\n"
    "\tm.insert(\"hot\", ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE x: integer) RETURNS IMMUTABLE VALUE integer "
    "THEN x + 1000)\n"
    "\tRETURN ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN x + 7\n"
    "END FUNCTION side\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: SHARED Map OF string TO ("
    FN_TYPE ") = Map OF string TO (" FN_TYPE ") "
    "{ \"hot\": ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS "
    "IMMUTABLE VALUE integer:\n"
    "\t\tDEFER print(\"tick {x}\")\n"
    "\t\tRETURN x * 3 + 1\n"
    "\tEND } AS SHARED Map OF string TO (" FN_TYPE ")\n"
    "\tprint(m.get_or(\"hot\", side(m))(10))\n"
    "\tprint(m.get_or(\"hot\", side(m))(10))\n"
    "\tprint(m.get_or(\"absent\", side(m))(10))\n"
    "END FUNCTION main\n";

static const char *ERROR_SOURCE =
    "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE "
    FN_TYPE ":\n"
    "\tprint(\"boom\")\n"
    "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
    "ARRAY 1 END\n"
    "\tprint(xs AT 5)\n"
    "\tRETURN ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
    "END FUNCTION boom\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO ("
    FN_TYPE ") = Map OF string TO (" FN_TYPE ") "
    "{ \"hot\": ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x * 3 + 1 }\n"
    "\tprint(m.get_or(\"hot\", boom())(10))\n"
    "\tprint(\"unreached\")\n"
    "END FUNCTION main\n";

void test_regression_286_get_or_provenance(void) {
    size_t baseline = freya_runtime_live_objects();

    expect_hot("get_or present key", HOT_HIT_SOURCE,
               "2897867\n");
    expect_hot("get_or absent key", HOT_MISS_SOURCE,
               "1099289\n");
    expect_hot("get_or alternating key",
               HOT_ALTERNATING_SOURCE, "1998569\n");
    expect_hot("get_or dynamic value", HOT_DYNAMIC_SOURCE,
               "60000\n40000\n");
    expect_matches_vm(EXACT_SOURCE,
                      "31\n17\n1010\n1001\n8\n1002\n9\n");
    expect_matches_vm(ORDER_SOURCE,
                      "default\ntick 10\n31\n"
                      "default\n1010\n"
                      "default\n17\n");
    expect_error_matches_vm(ERROR_SOURCE, "boom\n",
                            "out of bounds");

    TEST_ASSERT_EQUAL_UINT(baseline,
                           freya_runtime_live_objects());
}
