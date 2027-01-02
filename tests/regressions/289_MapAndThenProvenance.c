#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the provenance scan had no case for the
   Maybe or Result map or and_then core method, so the
   result named no candidate at all and a closure or
   dynamic value read out of it - the value_or default
   alone guarding - guard-missed into the shared helper
   on every present call, however the receiver was
   built. The result now carries the callback result
   for a present receiver, wrapped in a variant 0 place
   for map and bare for and_then, and the variant 1
   place with its error payload for an absent receiver,
   present contributions merging before absent ones so
   a Failure crowd cannot spend every guard first. The
   receiver payload fills the parameter of a literal or
   named callback, so a callback returning its parameter
   or a Some or Success wrapping it names the payload.
   The guards remain the authority: a payload swapped
   for a closure no filling named guard-misses with
   exact results, an absent receiver never calls the
   callback, and error and defer inside the callback
   and the spliced body match the VM exactly. The
   native call count is the teeth: a present hot loop
   enters a native frame for the callback itself, and
   without the merge it enters a second one for the
   shared call on every iteration. */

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
                       const char *expected, size_t limit) {
    RunResult jit = run_source_options(source, 1, 1);
    char message[128];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "map result was not spliced");
    snprintf(message, sizeof message,
             "%s: hot call still entered native frames: "
             "%zu calls",
             label, jit.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < limit,
                             message);
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
    (void)label;
    (void)limit;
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
#define MAP_ID                                                         \
    ".map(ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE              \
    ") RETURNS IMMUTABLE VALUE " FN_TYPE " THEN f)"
#define AND_THEN_ID                                                    \
    ".and_then(ANONYMOUS FUNCTION (IMMUTABLE VALUE f: "                \
    FN_TYPE ") RETURNS IMMUTABLE VALUE " MAYBE_FN                      \
    " THEN Some(f))"
#define AND_THEN_ID_RESULT                                             \
    ".and_then(ANONYMOUS FUNCTION (IMMUTABLE VALUE f: "                \
    FN_TYPE ") RETURNS IMMUTABLE VALUE " RESULT_FN                     \
    " THEN Success(f))"
#define HOT_LOOP(EXPR)                                                 \
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"                    \
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"                        \
    "\tWHILE i LESS THAN 20000:\n"                                     \
    "\t\tBIND total + " EXPR ".value_or(fallback)"                     \
    "(i % 97) TO total\n"                                              \
    "\t\tBIND i + 1 TO i\n"                                            \
    "\tEND\n"                                                          \
    "\tprint(total)\n"                                                 \
    "END FUNCTION main\n"
#define HOT_MAIN(DECL, EXPR)                                           \
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"          \
    DECL FALLBACK_DECL HOT_LOOP(EXPR)

static const char *HOT_MAP_SOME_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n",
    "opt" MAP_ID);
static const char *HOT_MAP_NONE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN " = None\n",
    "opt" MAP_ID);
static const char *HOT_AND_THEN_SOME_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n",
    "opt" AND_THEN_ID);
static const char *HOT_AND_THEN_NONE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN " = None\n",
    "opt" AND_THEN_ID);
static const char *HOT_MAP_SUCCESS_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Success(" HOT_FN ")\n",
    "res" MAP_ID);
static const char *HOT_MAP_FAILURE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Failure(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN x + 1000)\n",
    "res" MAP_ID);
static const char *HOT_AND_THEN_SUCCESS_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Success(" HOT_FN ")\n",
    "res" AND_THEN_ID_RESULT);
static const char *HOT_AND_THEN_FAILURE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Failure(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN x + 1000)\n",
    "res" AND_THEN_ID_RESULT);

/* The callback builds the closure the result carries,
   capturing its parameter. */
static const char *HOT_MAP_MAKE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF integer"
    " = Some(1)\n",
    "opt.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE n: "
    "integer) RETURNS IMMUTABLE VALUE " FN_TYPE
    " THEN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE n "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN x * 3 + n)");
static const char *HOT_AND_THEN_MAKE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF integer"
    " = Some(1)\n",
    "opt.and_then(ANONYMOUS FUNCTION (IMMUTABLE VALUE n: "
    "integer) RETURNS IMMUTABLE VALUE " MAYBE_FN
    " THEN Some(ANONYMOUS FUNCTION CAPTURE IMMUTABLE "
    "VALUE n (IMMUTABLE VALUE x: integer) RETURNS "
    "IMMUTABLE VALUE integer THEN x * 3 + n))");

/* A named callback fills its parameter the same way a
   literal one does. */
static const char *HOT_NAMED_SOURCE =
    "PRIVATE FUNCTION identity(IMMUTABLE VALUE f: " FN_TYPE
    ") RETURNS IMMUTABLE VALUE " FN_TYPE ":\n"
    "\tRETURN f\n"
    "END FUNCTION identity\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" FALLBACK_DECL
    HOT_LOOP("opt.map(identity)");

/* An array alternating Some and None at an unknown
   index: both the payload and the default guard at the
   one call site after the map. */
static const char *HOT_ALTERNATING_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opts: ARRAY OF (" MAYBE_FN
    ") = ARRAY Some(" HOT_FN "), None END\n",
    "(opts AT (i % 2))" MAP_ID);

/* Eight Failure elements behind one Success, read at
   an unknown index and mapped: naming the absent
   fillings first would spend the guards before the
   Success payload, so the alternating loop would
   guard-miss on every present iteration. */
#define FAILURE_ELEM(N)                                                \
    ", Failure(ANONYMOUS FUNCTION "                                    \
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "                  \
    "VALUE integer THEN x + 100" #N ")"
static const char *HOT_CROWD_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE results: ARRAY OF ("
    RESULT_FN ") = ARRAY Success(" HOT_FN ")"
    FAILURE_ELEM(1) FAILURE_ELEM(2) FAILURE_ELEM(3)
        FAILURE_ELEM(4) FAILURE_ELEM(5) FAILURE_ELEM(6)
            FAILURE_ELEM(7) FAILURE_ELEM(8) " END\n",
    "(results AT (i % 2))" MAP_ID);

/* A bound map get names its element directly, with no
   enumeration place around it; the map takes that
   element as the present payload. */
static const char *HOT_BOUND_GET_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO ("
    FN_TYPE ") = Map OF string TO (" FN_TYPE ") "
    "{ \"hot\": " HOT_FN " }\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = m.get(\"hot\")\n",
    "opt" MAP_ID);

/* Two maps in a chain: the second callback parameter is
   filled by the first map result payload. */
static const char *HOT_CHAIN_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n",
    "opt" MAP_ID MAP_ID);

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
    "\tIMMUTABLE VALUE VARIABLE fallback: SHARED DYNAMIC "
    "Bump = NEW S2(n: 0) AS SHARED DYNAMIC Bump\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE hit: SHARED DYNAMIC Bump "
    "= opt.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE d: "
    "SHARED DYNAMIC Bump) RETURNS IMMUTABLE VALUE "
    "SHARED DYNAMIC Bump THEN d).value_or(fallback)\n"
    "\t\tBIND hit.bump() TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(fallback.get())\n"
    "END FUNCTION main\n";

/* A payload swapped for a closure no filling named, a
   nested Maybe, factories returning Maybe and Result,
   a bound map get present and absent, an array pop
   present and empty, an unknown receiver from a std
   parse, a variable callback, a callback returning an
   absent value, and an array payload read back out of
   the mapped entry: exact results throughout. */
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
    "\tprint(opt" MAP_ID ".value_or(fallback)(10))\n"
    "\tBIND Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x + 1000) TO opt\n"
    "\tprint(opt" MAP_ID ".value_or(fallback)(10))\n"
    "\tBIND None TO opt\n"
    "\tprint(opt" MAP_ID ".value_or(fallback)(10))\n"
    "\tprint(pick_maybe(TRUE)" MAP_ID
    ".value_or(fallback)(1))\n"
    "\tprint(pick_maybe(FALSE)" AND_THEN_ID
    ".value_or(fallback)(1))\n"
    "\tprint(pick_result(TRUE)" MAP_ID
    ".value_or(fallback)(1))\n"
    "\tprint(pick_result(FALSE)" AND_THEN_ID_RESULT
    ".value_or(fallback)(1))\n"
    "\tIMMUTABLE VALUE VARIABLE nested: Maybe OF ("
    MAYBE_FN ") = Some(Some(" HOT_FN "))\n"
    "\tprint(nested.map(ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE inner: " MAYBE_FN ") RETURNS IMMUTABLE VALUE "
    MAYBE_FN " THEN inner).value_or(None)"
    ".value_or(fallback)(2))\n"
    "END FUNCTION main\n";

static const char *EXACT_SOURCE_2 =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO ("
    FN_TYPE ") = Map OF string TO (" FN_TYPE ") "
    "{ \"hot\": " HOT_FN " }\n"
    "\tprint(m.get(\"hot\")" MAP_ID
    ".value_or(fallback)(3))\n"
    "\tprint(m.get(\"gone\")" MAP_ID
    ".value_or(fallback)(3))\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF (" FN_TYPE
    ") = ARRAY " HOT_FN " END\n"
    "\tprint(xs.pop()" MAP_ID ".value_or(fallback)(4))\n"
    "\tprint(xs.pop()" MAP_ID ".value_or(fallback)(4))\n"
    "END FUNCTION main\n";

static const char *EXACT_SOURCE_3 =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tprint(\"1\".parse_integer().map(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE "
    "VALUE " FN_TYPE " THEN ANONYMOUS FUNCTION CAPTURE "
    "IMMUTABLE VALUE n (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x * 3 + n)"
    ".value_or(fallback)(5))\n"
    "\tprint(\"nope\".parse_integer().map(ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE n: integer) RETURNS "
    "IMMUTABLE VALUE " FN_TYPE " THEN ANONYMOUS FUNCTION "
    "CAPTURE IMMUTABLE VALUE n (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x * 3 + n).value_or(fallback)(5))\n"
    "\tIMMUTABLE VALUE VARIABLE id: Function(IMMUTABLE "
    "VALUE " FN_TYPE ") RETURNS IMMUTABLE VALUE " FN_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE
    ") RETURNS IMMUTABLE VALUE " FN_TYPE " THEN f\n"
    "\tBIND Some(" HOT_FN ") TO opt\n"
    "\tprint(opt.map(id).value_or(fallback)(6))\n"
    "\tprint(opt.and_then(ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE f: " FN_TYPE ") RETURNS IMMUTABLE VALUE "
    MAYBE_FN " THEN None).value_or(fallback)(6))\n"
    "\tIMMUTABLE VALUE VARIABLE boxed: Maybe OF "
    "(ARRAY OF (" FN_TYPE ")) = Some(ARRAY " HOT_FN
    " END)\n"
    "\tprint((boxed.map(ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE fs: ARRAY OF (" FN_TYPE ")) RETURNS IMMUTABLE "
    "VALUE ARRAY OF (" FN_TYPE ") THEN fs)"
    ".value_or(ARRAY fallback END) AT 0)(5))\n"
    "\tIMMUTABLE VALUE VARIABLE keys: Map OF string TO "
    "integer = Map OF string TO integer { \"hot\": 42 }\n"
    "\tprint(keys.get_or(Some(\"hot\").map(ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE s: string) RETURNS "
    "IMMUTABLE VALUE string THEN s).value_or(\"gone\"), "
    "-1))\n"
    "\tIMMUTABLE VALUE VARIABLE fns: ARRAY OF (" FN_TYPE
    ") = ARRAY fallback, " HOT_FN " END\n"
    "\tprint((fns AT (Some(1).map(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN n).value_or(0)))(7))\n"
    "END FUNCTION main\n";

/* The error payload survives map and and_then: a
   pattern payload read out of either names the error
   closure, and a present pattern names the value. */
static const char *PATTERN_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE bad: " RESULT_FN
    " = Failure(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x + 1000)\n"
    "\tIMMUTABLE VALUE VARIABLE good: " RESULT_FN
    " = Success(" HOT_FN ")\n"
    "\tprint(MATCH bad" MAP_ID " { CASE Success(IMMUTABLE "
    "VALUE f) THEN f(1), CASE Failure(IMMUTABLE VALUE e) "
    "THEN e(1) })\n"
    "\tprint(MATCH bad" AND_THEN_ID_RESULT
    " { CASE Success(IMMUTABLE VALUE f) THEN f(2), "
    "CASE Failure(IMMUTABLE VALUE e) THEN e(2) })\n"
    "\tprint(MATCH good" MAP_ID " { CASE Success(IMMUTABLE "
    "VALUE f) THEN f(3), CASE Failure(IMMUTABLE VALUE e) "
    "THEN e(3) })\n"
    "END FUNCTION main\n";

/* An absent receiver never calls the callback, the
   default evaluates whether or not the payload is
   present, and defer inside the callback and the
   payload closure runs on the spliced path in order. */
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
    "\tprint(opt.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE "
    "f: " FN_TYPE ") RETURNS IMMUTABLE VALUE " FN_TYPE
    ":\n"
    "\t\tDEFER print(\"mapped\")\n"
    "\t\tRETURN f\n"
    "\tEND).value_or(side())(10))\n"
    "\tprint(none_opt.map(ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE f: " FN_TYPE ") RETURNS IMMUTABLE VALUE "
    FN_TYPE ":\n"
    "\t\tprint(\"called\")\n"
    "\t\tRETURN f\n"
    "\tEND).value_or(side())(10))\n"
    "\tprint(none_opt.and_then(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE f: " FN_TYPE ") RETURNS IMMUTABLE "
    "VALUE " MAYBE_FN ":\n"
    "\t\tprint(\"called\")\n"
    "\t\tRETURN Some(f)\n"
    "\tEND).value_or(side())(10))\n"
    "END FUNCTION main\n";

/* An error in the callback propagates for a present
   receiver with its defer, and an error inside the
   payload closure propagates out of the splice. */
static const char *CALLBACK_ERROR_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tprint(opt.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE "
    "f: " FN_TYPE ") RETURNS IMMUTABLE VALUE " FN_TYPE
    ":\n"
    "\t\tDEFER print(\"mapped\")\n"
    "\t\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer "
    "= ARRAY 1 END\n"
    "\t\tprint(xs AT 5)\n"
    "\t\tRETURN f\n"
    "\tEND).value_or(fallback)(10))\n"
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
    "\tprint(opt" MAP_ID ".value_or(fallback)(10))\n"
    "\tprint(\"unreached\")\n"
    "END FUNCTION main\n";

void test_regression_289_map_and_then_provenance(void) {
    size_t baseline = freya_runtime_live_objects();

    /* A present loop enters one native frame per
       iteration for the callback itself; without the
       merge the shared call enters a second. An absent
       loop calls no callback and splices the default.
       A chained loop enters one frame per callback. */
    expect_hot("map Some", HOT_MAP_SOME_SOURCE,
               "2897867\n", 30000);
    expect_hot("map None", HOT_MAP_NONE_SOURCE,
               "1099289\n", 2000);
    expect_hot("and_then Some", HOT_AND_THEN_SOME_SOURCE,
               "2897867\n", 30000);
    expect_hot("and_then None", HOT_AND_THEN_NONE_SOURCE,
               "1099289\n", 2000);
    expect_hot("map Success", HOT_MAP_SUCCESS_SOURCE,
               "2897867\n", 30000);
    expect_hot("map Failure", HOT_MAP_FAILURE_SOURCE,
               "1099289\n", 2000);
    expect_hot("and_then Success",
               HOT_AND_THEN_SUCCESS_SOURCE, "2897867\n",
               30000);
    expect_hot("and_then Failure",
               HOT_AND_THEN_FAILURE_SOURCE, "1099289\n",
               2000);
    expect_hot("map make", HOT_MAP_MAKE_SOURCE,
               "2897867\n", 30000);
    expect_hot("and_then make", HOT_AND_THEN_MAKE_SOURCE,
               "2897867\n", 30000);
    expect_hot("map named identity", HOT_NAMED_SOURCE,
               "2897867\n", 30000);
    expect_hot("map alternating array",
               HOT_ALTERNATING_SOURCE, "1998569\n", 30000);
    expect_hot("map Failure crowd", HOT_CROWD_SOURCE,
               "1998569\n", 30000);
    expect_hot("map bound map get", HOT_BOUND_GET_SOURCE,
               "2897867\n", 30000);
    expect_hot("map chain", HOT_CHAIN_SOURCE,
               "2897867\n", 50000);
    expect_hot("map dynamic value", HOT_DYNAMIC_SOURCE,
               "20000\n0\n", 30000);
    expect_matches_vm(EXACT_SOURCE,
                      "31\n1010\n17\n4\n8\n4\n8\n7\n");
    expect_matches_vm(EXACT_SOURCE_2,
                      "10\n10\n13\n11\n");
    expect_matches_vm(EXACT_SOURCE_3,
                      "16\n12\n19\n13\n16\n42\n22\n");
    expect_matches_vm(PATTERN_SOURCE, "1001\n1002\n10\n");
    expect_matches_vm(ORDER_SOURCE,
                      "mapped\ndefault\ntick 10\n31\n"
                      "default\n17\n"
                      "default\n17\n");
    expect_error_matches_vm(CALLBACK_ERROR_SOURCE,
                            "mapped\n", "out of bounds");
    expect_error_matches_vm(PAYLOAD_ERROR_SOURCE,
                            "tick 10\n", "out of bounds");

    TEST_ASSERT_EQUAL_UINT(baseline,
                           freya_runtime_live_objects());
}
