#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the provenance scan had no case for the
   unfused Maybe or Result value_or core method, so a
   closure or dynamic value read out of a Some, None,
   Success, or Failure named no candidate at all and
   guard-missed into the shared helper on every call,
   however the receiver was built. The value_or entry
   now merges the payload a variant 0 place carries -
   or the element a map get or array pop named directly
   - with the default, while a variant 1 place
   contributes nothing: its payload is void or the
   error, and naming error closures would crowd the
   value and the default out of the eight guards. The
   guards remain the authority: a payload swapped for a
   closure no filling named guard-misses with exact
   results and swapping to None hits the default again,
   the default evaluates whether or not the payload is
   present, and error and defer inside the spliced body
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
                             "value_or result was not spliced");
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
#define MAYBE_FN "Maybe OF (" FN_TYPE ")"
#define RESULT_FN                                                      \
    "Result OF (" FN_TYPE ") AND (" FN_TYPE ")"
#define HOT_FN                                                         \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "                  \
    "RETURNS IMMUTABLE VALUE integer THEN x * 3 + 1"
#define FALLBACK_FN                                                    \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "                  \
    "RETURNS IMMUTABLE VALUE integer THEN x + 7"
#define FALLBACK_DECL                                                  \
    "\tIMMUTABLE VALUE VARIABLE fallback: " FN_TYPE                    \
    " = " FALLBACK_FN "\n"
#define HOT_LOOP(RECEIVER)                                             \
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"                    \
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"                        \
    "\tWHILE i LESS THAN 20000:\n"                                     \
    "\t\tBIND total + " RECEIVER ".value_or(fallback)"                 \
    "(i % 97) TO total\n"                                              \
    "\t\tBIND i + 1 TO i\n"                                            \
    "\tEND\n"                                                          \
    "\tprint(total)\n"                                                 \
    "END FUNCTION main\n"

static const char *HOT_SOME_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" FALLBACK_DECL HOT_LOOP("opt");

static const char *HOT_NONE_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN " = None\n"
    FALLBACK_DECL HOT_LOOP("opt");

static const char *HOT_SUCCESS_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Success(" HOT_FN ")\n" FALLBACK_DECL HOT_LOOP("res");

static const char *HOT_FAILURE_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Failure("
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x + 1000)\n"
    FALLBACK_DECL HOT_LOOP("res");

/* An array alternating Some and None at an unknown
   index: both the payload and the default guard at the
   one call site. */
static const char *HOT_ALTERNATING_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opts: ARRAY OF (" MAYBE_FN
    ") = ARRAY Some(" HOT_FN "), None END\n"
    FALLBACK_DECL HOT_LOOP("(opts AT (i % 2))");

/* A bound map get names its element directly, with no
   enumeration place around it; the value_or merge takes
   that element as the payload side. */
static const char *HOT_BOUND_GET_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO ("
    FN_TYPE ") = Map OF string TO (" FN_TYPE ") "
    "{ \"hot\": " HOT_FN " }\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = m.get(\"hot\")\n" FALLBACK_DECL HOT_LOOP("opt");

/* Eight Failure elements behind one Success, read at
   an unknown index: naming the error payloads would
   fill every guard before the default is merged, so
   the alternating loop would guard-miss on every
   Failure iteration. Only the Success payload and the
   default may guard. */
#define FAILURE_ELEM(N)                                                \
    ", Failure(ANONYMOUS FUNCTION "                                    \
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "                  \
    "VALUE integer THEN x + 100" #N ")"
static const char *HOT_CROWD_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE results: ARRAY OF ("
    RESULT_FN ") = ARRAY Success(" HOT_FN ")"
    FAILURE_ELEM(1) FAILURE_ELEM(2) FAILURE_ELEM(3)
        FAILURE_ELEM(4) FAILURE_ELEM(5) FAILURE_ELEM(6)
            FAILURE_ELEM(7) FAILURE_ELEM(8) " END\n"
    FALLBACK_DECL HOT_LOOP("(results AT (i % 2))");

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
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF "
    "(SHARED DYNAMIC Bump) = Some(NEW S1(n: 0) AS "
    "SHARED DYNAMIC Bump)\n"
    "\tIMMUTABLE VALUE VARIABLE none_opt: Maybe OF "
    "(SHARED DYNAMIC Bump) = None\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: SHARED DYNAMIC "
    "Bump = NEW S2(n: 0) AS SHARED DYNAMIC Bump\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE hit: SHARED DYNAMIC Bump "
    "= opt.value_or(fallback)\n"
    "\t\tBIND hit.bump() TO total\n"
    "\t\tMUTABLE VALUE VARIABLE miss: SHARED DYNAMIC Bump "
    "= none_opt.value_or(fallback)\n"
    "\t\tBIND total + miss.bump() TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(fallback.get())\n"
    "END FUNCTION main\n";

/* A payload swapped for a closure no filling named, a
   nested Maybe, factories returning Maybe and Result,
   a bound map get present and absent, an array pop
   present and empty, and an array payload read back
   out of the merged entry: exact results throughout. */
static const char *EXACT_SOURCE =
    "PRIVATE FUNCTION pick_maybe(IMMUTABLE VALUE flag: "
    "boolean) RETURNS IMMUTABLE VALUE " MAYBE_FN ":\n"
    "\tRETURN CHOOSE Some(" HOT_FN ") WHEN flag "
    "OTHERWISE None\n"
    "END FUNCTION pick_maybe\n"
    "PRIVATE FUNCTION pick_result(IMMUTABLE VALUE flag: "
    "boolean) RETURNS IMMUTABLE VALUE " RESULT_FN ":\n"
    "\tRETURN CHOOSE Success(" HOT_FN ") WHEN flag "
    "OTHERWISE Failure(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN x + 1000)\n"
    "END FUNCTION pick_result\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tprint(opt.value_or(fallback)(10))\n"
    "\tBIND Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x + 1000) TO opt\n"
    "\tprint(opt.value_or(fallback)(10))\n"
    "\tBIND None TO opt\n"
    "\tprint(opt.value_or(fallback)(10))\n"
    "\tprint(pick_maybe(TRUE).value_or(fallback)(1))\n"
    "\tprint(pick_maybe(FALSE).value_or(fallback)(1))\n"
    "\tprint(pick_result(TRUE).value_or(fallback)(1))\n"
    "\tprint(pick_result(FALSE).value_or(fallback)(1))\n"
    "\tIMMUTABLE VALUE VARIABLE nested: Maybe OF ("
    MAYBE_FN ") = Some(Some(" HOT_FN "))\n"
    "\tprint(nested.value_or(None).value_or(fallback)(2))\n"
    "\tIMMUTABLE VALUE VARIABLE empty_nested: Maybe OF ("
    MAYBE_FN ") = None\n"
    "\tprint(empty_nested.value_or(None)"
    ".value_or(fallback)(2))\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO ("
    FN_TYPE ") = Map OF string TO (" FN_TYPE ") "
    "{ \"hot\": " HOT_FN " }\n"
    "\tIMMUTABLE VALUE VARIABLE bound: " MAYBE_FN
    " = m.get(\"hot\")\n"
    "\tprint(bound.value_or(fallback)(3))\n"
    "\tIMMUTABLE VALUE VARIABLE missing: " MAYBE_FN
    " = m.get(\"gone\")\n"
    "\tprint(missing.value_or(fallback)(3))\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF (" FN_TYPE
    ") = ARRAY " HOT_FN " END\n"
    "\tprint(xs.pop().value_or(fallback)(4))\n"
    "\tprint(xs.pop().value_or(fallback)(4))\n"
    "\tIMMUTABLE VALUE VARIABLE boxed: Maybe OF "
    "(ARRAY OF (" FN_TYPE ")) = Some(ARRAY " HOT_FN
    " END)\n"
    "\tprint((boxed.value_or(ARRAY fallback END) AT 0)(5))\n"
    "\tIMMUTABLE VALUE VARIABLE unboxed: Maybe OF "
    "(ARRAY OF (" FN_TYPE ")) = None\n"
    "\tprint((unboxed.value_or(ARRAY fallback END) AT 0)"
    "(5))\n"
    "END FUNCTION main\n";

/* The default evaluates whether or not the payload is
   present, and defer inside the payload closure runs
   on the spliced path. */
static const char *ORDER_SOURCE =
    "PRIVATE FUNCTION side() RETURNS IMMUTABLE VALUE "
    FN_TYPE ":\n"
    "\tprint(\"default\")\n"
    "\tRETURN " FALLBACK_FN "\n"
    "END FUNCTION side\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tDEFER print(\"tick {x}\")\n"
    "\t\tRETURN x * 3 + 1\n"
    "\tEND)\n"
    "\tIMMUTABLE VALUE VARIABLE none_opt: " MAYBE_FN
    " = None\n"
    "\tprint(opt.value_or(side())(10))\n"
    "\tprint(none_opt.value_or(side())(10))\n"
    "END FUNCTION main\n";

/* An error in the default propagates for a present
   payload, and an error inside the payload closure
   propagates out of the splice. */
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
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tprint(opt.value_or(boom())(10))\n"
    "\tprint(\"unreached\")\n"
    "END FUNCTION main\n";

static const char *PAYLOAD_ERROR_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tDEFER print(\"tick {x}\")\n"
    "\t\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer "
    "= ARRAY 1 END\n"
    "\t\tRETURN (xs AT 5) + x\n"
    "\tEND)\n"
    "\tprint(opt.value_or(fallback)(10))\n"
    "\tprint(\"unreached\")\n"
    "END FUNCTION main\n";

void test_regression_287_value_or_provenance(void) {
    size_t baseline = freya_runtime_live_objects();

    expect_hot("value_or Some", HOT_SOME_SOURCE,
               "2897867\n");
    expect_hot("value_or None", HOT_NONE_SOURCE,
               "1099289\n");
    expect_hot("value_or Success", HOT_SUCCESS_SOURCE,
               "2897867\n");
    expect_hot("value_or Failure", HOT_FAILURE_SOURCE,
               "1099289\n");
    expect_hot("value_or alternating array",
               HOT_ALTERNATING_SOURCE, "1998569\n");
    expect_hot("value_or bound map get",
               HOT_BOUND_GET_SOURCE, "2897867\n");
    expect_hot("value_or Failure crowd", HOT_CROWD_SOURCE,
               "1998569\n");
    expect_hot("value_or dynamic value", HOT_DYNAMIC_SOURCE,
               "60000\n40000\n");
    expect_matches_vm(EXACT_SOURCE,
                      "31\n1010\n17\n4\n8\n4\n8\n7\n9\n"
                      "10\n10\n13\n11\n16\n12\n");
    expect_matches_vm(ORDER_SOURCE,
                      "default\ntick 10\n31\n"
                      "default\n17\n");
    expect_error_matches_vm(ERROR_SOURCE, "boom\n",
                            "out of bounds");
    expect_error_matches_vm(PAYLOAD_ERROR_SOURCE,
                            "tick 10\n", "out of bounds");

    TEST_ASSERT_EQUAL_UINT(baseline,
                           freya_runtime_live_objects());
}
