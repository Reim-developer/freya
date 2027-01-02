#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a Maybe or Result map or and_then call
   entered the core-method helper and then a synchronous
   callback frame on every present iteration, even when
   provenance named the callback and the value read out
   of the result spliced at the next call. The general
   inline transform now rewrites the core method itself:
   a flagged entry falls through only with no finalizer
   queued, no sort comparator guard active, an
   enumeration receiver, and a function callback, and
   every other shape takes the shared core-method helper
   with the operands untouched. The generated sequence
   branches on the variant tag, calls the callback on
   the retained payload through the ordinary guarded
   closure splice (or the shared CALL_VALUE helper when
   no candidate splices), wraps a map result in variant
   zero, returns an and_then result bare, builds the
   absent value without calling the callback, releases
   the receiver before the callback, and drains any
   finalizer those releases queued before the next
   instruction. The native call count is the teeth: a
   present hot loop entered one native frame per
   iteration for the callback before the rewrite and
   enters none after it. Absent receivers, a callback
   swapped for one no filling named, wide payloads and
   errors, a generator callback, defer and error inside
   the callback, a finalizer queued by the receiver
   release, the recursion limit at a present callback
   with an absent receiver succeeding at the same
   depth, and a map inside a sort comparator all match
   the VM exactly. */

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
                             "core map was not spliced");
    snprintf(message, sizeof message,
             "%s: hot map still entered native frames: "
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
#define ID_TYPE                                                        \
    "Function(IMMUTABLE VALUE " FN_TYPE ") RETURNS "                   \
    "IMMUTABLE VALUE " FN_TYPE
#define WRAP_TYPE                                                      \
    "Function(IMMUTABLE VALUE " FN_TYPE ") RETURNS "                   \
    "IMMUTABLE VALUE Maybe OF (" FN_TYPE ")"
#define WRAP_RESULT_TYPE                                               \
    "Function(IMMUTABLE VALUE " FN_TYPE ") RETURNS "                   \
    "IMMUTABLE VALUE Result OF (" FN_TYPE ") AND (" FN_TYPE ")"
#define MAYBE_FN "Maybe OF (" FN_TYPE ")"
#define RESULT_FN                                                      \
    "Result OF (" FN_TYPE ") AND (" FN_TYPE ")"
#define HOT_FN                                                         \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "                  \
    "RETURNS IMMUTABLE VALUE integer THEN x * 3 + 1"
#define FALLBACK_FN                                                    \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "                  \
    "RETURNS IMMUTABLE VALUE integer THEN x + 7"
#define ID_FN                                                          \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE                   \
    ") RETURNS IMMUTABLE VALUE " FN_TYPE " THEN f"
#define WRAP_FN                                                        \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE                   \
    ") RETURNS IMMUTABLE VALUE " MAYBE_FN " THEN Some(f)"
#define WRAP_RESULT_FN                                                 \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE                   \
    ") RETURNS IMMUTABLE VALUE " RESULT_FN " THEN Success(f)"
#define FALLBACK_DECL                                                  \
    "\tIMMUTABLE VALUE VARIABLE fallback: " FN_TYPE                    \
    " = " FALLBACK_FN "\n"
#define ID_DECL                                                        \
    "\tIMMUTABLE VALUE VARIABLE id: " ID_TYPE " = " ID_FN "\n"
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

/* Present and absent receivers through a variable
   callback, both methods, both receivers. */
static const char *HOT_VAR_MAP_SOME_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" ID_DECL,
    "opt.map(id)");
static const char *HOT_VAR_MAP_NONE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN " = None\n"
    ID_DECL,
    "opt.map(id)");
static const char *HOT_VAR_AND_THEN_SOME_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: " WRAP_TYPE
    " = " WRAP_FN "\n",
    "opt.and_then(wrap)");
static const char *HOT_VAR_AND_THEN_NONE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN " = None\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: " WRAP_TYPE
    " = " WRAP_FN "\n",
    "opt.and_then(wrap)");
static const char *HOT_VAR_MAP_SUCCESS_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Success(" HOT_FN ")\n" ID_DECL,
    "res.map(id)");
static const char *HOT_VAR_MAP_FAILURE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Failure(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN x + 1000)\n" ID_DECL,
    "res.map(id)");
static const char *HOT_VAR_AND_THEN_SUCCESS_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Success(" HOT_FN ")\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: " WRAP_RESULT_TYPE
    " = " WRAP_RESULT_FN "\n",
    "res.and_then(wrap)");
static const char *HOT_VAR_AND_THEN_FAILURE_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: " RESULT_FN
    " = Failure(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN x + 1000)\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: " WRAP_RESULT_TYPE
    " = " WRAP_RESULT_FN "\n",
    "res.and_then(wrap)");

/* A literal callback, a named callback, and a scalar
   payload through a variable callback. */
static const char *HOT_LITERAL_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n",
    "opt.map(" ID_FN ")");
static const char *HOT_NAMED_SOURCE =
    "PRIVATE FUNCTION identity(IMMUTABLE VALUE f: " FN_TYPE
    ") RETURNS IMMUTABLE VALUE " FN_TYPE ":\n"
    "\tRETURN f\n"
    "END FUNCTION identity\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" FALLBACK_DECL
    HOT_LOOP("opt.map(identity)");
static const char *HOT_SCALAR_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF integer"
    " = Some(41)\n"
    "\tIMMUTABLE VALUE VARIABLE bump: Function(IMMUTABLE "
    "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN n + 1\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + opt.map(bump).value_or(7)"
    " + i % 97 TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

/* A callback a factory returns on every iteration: the
   factory frame remains, the callback frame does not. */
static const char *HOT_FACTORY_SOURCE =
    "PRIVATE FUNCTION make_id() RETURNS IMMUTABLE VALUE "
    ID_TYPE ":\n"
    "\tRETURN " ID_FN "\n"
    "END FUNCTION make_id\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" FALLBACK_DECL
    HOT_LOOP("opt.map(make_id())");

/* A callback passed as a parameter of the hot
   function. */
static const char *HOT_PARAM_SOURCE =
    "PRIVATE FUNCTION run(IMMUTABLE VALUE id: " ID_TYPE
    ") RETURNS IMMUTABLE VALUE integer:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" FALLBACK_DECL
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + opt.map(id).value_or(fallback)"
    "(i % 97) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tRETURN total\n"
    "END FUNCTION run\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(run(" ID_FN "))\n"
    "END FUNCTION main\n";

/* Two identity callbacks alternating in an array read
   at an unknown index, and a present receiver
   alternating with an absent one. */
static const char *HOT_CALLBACK_ARRAY_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tIMMUTABLE VALUE VARIABLE ids: ARRAY OF (" ID_TYPE
    ") = ARRAY " ID_FN ", " ID_FN " END\n",
    "opt.map(ids AT (i % 2))");
static const char *HOT_ALTERNATING_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opts: ARRAY OF (" MAYBE_FN
    ") = ARRAY Some(" HOT_FN "), None END\n" ID_DECL,
    "(opts AT (i % 2)).map(id)");

/* A chained map, a wrapper function containing a map,
   and a callback whose body contains a map. */
static const char *HOT_CHAIN_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" ID_DECL,
    "opt.map(id).map(id)");
static const char *HOT_WRAPPER_SOURCE =
    "PRIVATE FUNCTION apply(IMMUTABLE VALUE opt: " MAYBE_FN
    ", IMMUTABLE VALUE id: " ID_TYPE
    ") RETURNS IMMUTABLE VALUE " MAYBE_FN ":\n"
    "\tRETURN opt.map(id)\n"
    "END FUNCTION apply\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" ID_DECL FALLBACK_DECL
    HOT_LOOP("apply(opt, id)");
static const char *HOT_CALLBACK_MAP_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" ID_DECL FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE outer: " WRAP_TYPE
    " = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE id "
    "(IMMUTABLE VALUE f: " FN_TYPE ") RETURNS IMMUTABLE "
    "VALUE " MAYBE_FN " THEN Some(f).map(id)\n"
    HOT_LOOP("opt.and_then(outer)");

/* A wider structure payload through a variable
   callback. */
static const char *HOT_WIDE_SOURCE =
    "PRIVATE STRUCTURE Triple:\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD a: integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD b: integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD c: integer\n"
    "END STRUCTURE Triple\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Triple"
    " = Some(NEW Triple(a: 1, b: 2, c: 3))\n"
    "\tIMMUTABLE VALUE VARIABLE id: Function(IMMUTABLE "
    "VALUE Triple) RETURNS IMMUTABLE VALUE Triple = "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE p: Triple) "
    "RETURNS IMMUTABLE VALUE Triple THEN p\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: Triple"
    " = NEW Triple(a: 7, b: 8, c: 9)\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + opt.map(id).value_or(fallback).a"
    " + i % 97 TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

/* Exact shapes the hot loops do not reach: a callback
   rebound to a function no filling named, a payload
   swapped for one no filling named, nested receivers,
   an and_then returning an absent receiver, a wider
   error payload preserved by both absent paths, a
   tuple payload, a shared array payload, and a
   generator callback the splice cannot take. */
static const char *EXACT_SOURCE =
    "PRIVATE STRUCTURE Triple:\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD a: integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD b: integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD c: integer\n"
    "END STRUCTURE Triple\n"
    "PRIVATE GENERATOR FUNCTION seq(IMMUTABLE VALUE n: "
    "integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
    "\tYIELD n\n"
    "\tYIELD n + 1\n"
    "END FUNCTION seq\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tMUTABLE VALUE VARIABLE id: " ID_TYPE " = " ID_FN "\n"
    "\tMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tBIND ANONYMOUS FUNCTION (IMMUTABLE VALUE f: "
    FN_TYPE ") RETURNS IMMUTABLE VALUE " FN_TYPE
    " THEN ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE f "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN f(x) + 1000 TO id\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tBIND " ID_FN " TO id\n"
    "\tBIND Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x + 1000) TO opt\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tIMMUTABLE VALUE VARIABLE nested: Maybe OF ("
    MAYBE_FN ") = Some(Some(" HOT_FN "))\n"
    "\tIMMUTABLE VALUE VARIABLE inner_id: Function"
    "(IMMUTABLE VALUE " MAYBE_FN ") RETURNS IMMUTABLE "
    "VALUE " MAYBE_FN " = ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE inner: " MAYBE_FN ") RETURNS IMMUTABLE VALUE "
    MAYBE_FN " THEN inner\n"
    "\tprint(nested.map(inner_id).value_or(None)"
    ".value_or(fallback)(2))\n"
    "\tIMMUTABLE VALUE VARIABLE drop: " WRAP_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE
    ") RETURNS IMMUTABLE VALUE " MAYBE_FN " THEN None\n"
    "\tBIND Some(" HOT_FN ") TO opt\n"
    "\tprint(opt.and_then(drop).value_or(fallback)(6))\n"
    "END FUNCTION main\n";
static const char *EXACT_WIDE_SOURCE =
    "PRIVATE STRUCTURE Triple:\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD a: integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD b: integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD c: integer\n"
    "END STRUCTURE Triple\n"
    "PRIVATE GENERATOR FUNCTION seq(IMMUTABLE VALUE n: "
    "integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
    "\tYIELD n\n"
    "\tYIELD n + 1\n"
    "END FUNCTION seq\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE failed: Result OF integer "
    "AND Triple = Failure(NEW Triple(a: 4, b: 5, c: 6))\n"
    "\tIMMUTABLE VALUE VARIABLE bump: Function(IMMUTABLE "
    "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN n + 1\n"
    "\tprint(failed.map(bump).value_or(7))\n"
    "\tprint(failed.map(bump).is_failure())\n"
    "\tIMMUTABLE VALUE VARIABLE wrap_int: Function"
    "(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
    "Result OF integer AND Triple = ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE "
    "VALUE Result OF integer AND Triple THEN Success(n)\n"
    "\tprint(failed.and_then(wrap_int).value_or(7))\n"
    "\tprint(failed.and_then(wrap_int).is_failure())\n"
    "\tIMMUTABLE VALUE VARIABLE pair_opt: Maybe OF "
    "(integer, integer) = Some((20, 22))\n"
    "\tIMMUTABLE VALUE VARIABLE pair_id: Function"
    "(IMMUTABLE VALUE (integer, integer)) RETURNS "
    "IMMUTABLE VALUE (integer, integer) = ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE p: (integer, integer)) "
    "RETURNS IMMUTABLE VALUE (integer, integer) THEN p\n"
    "\tprint(pair_opt.map(pair_id).value_or((0, 0)).0"
    " + pair_opt.map(pair_id).value_or((0, 0)).1)\n"
    "\tIMMUTABLE VALUE VARIABLE shared_opt: Maybe OF "
    "(SHARED ARRAY OF integer) = Some(ARRAY 40, 2 END "
    "AS SHARED ARRAY OF integer)\n"
    "\tIMMUTABLE VALUE VARIABLE shared_id: Function"
    "(IMMUTABLE VALUE SHARED ARRAY OF integer) RETURNS "
    "IMMUTABLE VALUE SHARED ARRAY OF integer = ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE xs: SHARED ARRAY OF "
    "integer) RETURNS IMMUTABLE VALUE SHARED ARRAY OF "
    "integer THEN xs\n"
    "\tIMMUTABLE VALUE VARIABLE shared_fallback: SHARED "
    "ARRAY OF integer = ARRAY 7 END AS SHARED ARRAY OF "
    "integer\n"
    "\tprint(shared_opt.map(shared_id)"
    ".value_or(shared_fallback) AT 0)\n"
    "\tIMMUTABLE VALUE VARIABLE empty: Iterator OF integer"
    " = ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE x: integer) RETURNS IMMUTABLE VALUE integer "
    "THEN x)\n"
    "\tprint(Some(41).map(seq).value_or(empty)"
    ".take(2).sum())\n"
    "END FUNCTION main\n";

/* An absent receiver never calls the callback, and
   defer inside it runs on the present path in order. */
static const char *ORDER_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tIMMUTABLE VALUE VARIABLE none_opt: " MAYBE_FN
    " = None\n"
    "\tIMMUTABLE VALUE VARIABLE id: " ID_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE
    ") RETURNS IMMUTABLE VALUE " FN_TYPE ":\n"
    "\t\tDEFER print(\"mapped\")\n"
    "\t\tRETURN f\n"
    "\tEND\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tprint(none_opt.map(id).value_or(fallback)(10))\n"
    "\tprint(none_opt.and_then(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE f: " FN_TYPE ") RETURNS IMMUTABLE "
    "VALUE " MAYBE_FN " THEN Some(f))"
    ".value_or(fallback)(10))\n"
    "END FUNCTION main\n";

/* An error in the callback propagates for a present
   receiver with its defer. */
static const char *CALLBACK_ERROR_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tIMMUTABLE VALUE VARIABLE id: " ID_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE f: " FN_TYPE
    ") RETURNS IMMUTABLE VALUE " FN_TYPE ":\n"
    "\t\tDEFER print(\"mapped\")\n"
    "\t\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer "
    "= ARRAY 1 END\n"
    "\t\tprint(xs AT 5)\n"
    "\t\tRETURN f\n"
    "\tEND\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tprint(\"unreached\")\n"
    "END FUNCTION main\n";

/* The receiver release queues a generator-drop
   finalizer; the drain after the map runs it before
   the addition reads the counter it increments. */
static const char *FINALIZER_SOURCE =
    "PRIVATE FUNCTION bump_counter(MUTABLE REFERENCE "
    "counter: integer) RETURNS IMMUTABLE VALUE void:\n"
    "\tBIND counter + 1 TO counter\n"
    "\tprint(\"cleanup {counter}\")\n"
    "END FUNCTION bump_counter\n"
    "PRIVATE GENERATOR FUNCTION g(MUTABLE REFERENCE "
    "counter: integer) RETURNS IMMUTABLE VALUE Iterator "
    "OF integer:\n"
    "\tDEFER bump_counter(counter)\n"
    "\tYIELD 1\n"
    "END FUNCTION g\n"
    "PRIVATE FUNCTION make_opt(MUTABLE REFERENCE "
    "counter: integer) RETURNS IMMUTABLE VALUE Maybe OF "
    "(Iterator OF integer):\n"
    "\tMUTABLE VALUE VARIABLE it: Iterator OF integer"
    " = g(counter)\n"
    "\tprint(it.take(1).sum())\n"
    "\tRETURN Some(it)\n"
    "END FUNCTION make_opt\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE counter: integer = 0\n"
    "\tIMMUTABLE VALUE VARIABLE pick: Function(IMMUTABLE "
    "VALUE Iterator OF integer) RETURNS IMMUTABLE VALUE "
    "integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE "
    "unused: Iterator OF integer) RETURNS IMMUTABLE "
    "VALUE integer THEN 41\n"
    "\tprint(make_opt(counter).map(pick).value_or(7)"
    " + counter)\n"
    "\tprint(counter)\n"
    "END FUNCTION main\n";

/* At the recursion limit an absent receiver succeeds
   without a call and a present receiver fails in the
   callback invocation, at the map span. */
static const char *DEPTH_SOURCE =
    "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\tIMMUTABLE VALUE VARIABLE bump: Function(IMMUTABLE "
    "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN x + 1\n"
    "\tIMMUTABLE VALUE VARIABLE none_int: Maybe OF integer"
    " = None\n"
    "\tIF n LESS THAN 1:\n"
    "\t\tprint(none_int.map(bump).value_or(7))\n"
    "\t\tprint(Some(41).map(bump).value_or(7))\n"
    "\t\tRETURN 0\n"
    "\tEND\n"
    "\tRETURN dive(n - 1)\n"
    "END FUNCTION dive\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(dive(254))\n"
    "END FUNCTION main\n";

/* A map inside a sort comparator keeps the shared
   core-method path under the comparator guard and
   sorts exactly; a callback mutating the sorted array
   through the map errors exactly. */
static const char *SORT_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer"
    " = ARRAY 3, 1, 2 END\n"
    "\tIMMUTABLE VALUE VARIABLE bump: Function(IMMUTABLE "
    "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN n * 10\n"
    "\txs.sort(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE "
    "bump (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE "
    "b: integer) RETURNS IMMUTABLE VALUE integer THEN "
    "Some(a).map(bump).value_or(0)"
    " - Some(b).map(bump).value_or(0))\n"
    "\tprint(xs AT 0)\n"
    "\tprint(xs AT 1)\n"
    "\tprint(xs AT 2)\n"
    "END FUNCTION main\n";
static const char *SORT_MUTATION_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer"
    " = ARRAY 3, 1, 2 END\n"
    "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE xs "
    "(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "Some(a).map(ANONYMOUS FUNCTION CAPTURE MUTABLE "
    "VALUE xs (IMMUTABLE VALUE n: integer) RETURNS "
    "IMMUTABLE VALUE integer:\n"
    "\t\txs.push(99)\n"
    "\t\tRETURN n\n"
    "\tEND).value_or(0) - b)\n"
    "\tprint(\"unreached\")\n"
    "END FUNCTION main\n";

void test_regression_293_core_map_splice(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Every present loop entered one native frame per
       iteration for the callback before the rewrite;
       the chained loop entered two, and the factory
       loop keeps its factory frame. Absent loops call
       no callback. */
    expect_hot("map variable Some", HOT_VAR_MAP_SOME_SOURCE,
               "2897867\n", 2000);
    expect_hot("map variable None", HOT_VAR_MAP_NONE_SOURCE,
               "1099289\n", 2000);
    expect_hot("and_then variable Some",
               HOT_VAR_AND_THEN_SOME_SOURCE, "2897867\n",
               2000);
    expect_hot("and_then variable None",
               HOT_VAR_AND_THEN_NONE_SOURCE, "1099289\n",
               2000);
    expect_hot("map variable Success",
               HOT_VAR_MAP_SUCCESS_SOURCE, "2897867\n", 2000);
    expect_hot("map variable Failure",
               HOT_VAR_MAP_FAILURE_SOURCE, "1099289\n", 2000);
    expect_hot("and_then variable Success",
               HOT_VAR_AND_THEN_SUCCESS_SOURCE, "2897867\n",
               2000);
    expect_hot("and_then variable Failure",
               HOT_VAR_AND_THEN_FAILURE_SOURCE, "1099289\n",
               2000);
    expect_hot("map literal callback", HOT_LITERAL_SOURCE,
               "2897867\n", 2000);
    expect_hot("map named callback", HOT_NAMED_SOURCE,
               "2897867\n", 2000);
    expect_hot("map scalar variable", HOT_SCALAR_SOURCE,
               "1799289\n", 2000);
    expect_hot("map factory callback", HOT_FACTORY_SOURCE,
               "2897867\n", 30000);
    expect_hot("map parameter callback", HOT_PARAM_SOURCE,
               "2897867\n", 2000);
    expect_hot("map callback array",
               HOT_CALLBACK_ARRAY_SOURCE, "2897867\n", 2000);
    expect_hot("map alternating receiver",
               HOT_ALTERNATING_SOURCE, "1998569\n", 2000);
    expect_hot("map variable chain", HOT_CHAIN_SOURCE,
               "2897867\n", 2000);
    expect_hot("map wrapper function", HOT_WRAPPER_SOURCE,
               "2897867\n", 2000);
    expect_hot("map callback containing map",
               HOT_CALLBACK_MAP_SOURCE, "2897867\n", 2000);
    expect_hot("map wide payload", HOT_WIDE_SOURCE,
               "979289\n", 2000);
    expect_matches_vm(EXACT_SOURCE,
                      "31\n1031\n1010\n7\n13\n");
    expect_matches_vm(EXACT_WIDE_SOURCE,
                      "7\ntrue\n7\ntrue\n42\n40\n83\n");
    expect_matches_vm(ORDER_SOURCE, "mapped\n31\n17\n17\n");
    expect_error_matches_vm(CALLBACK_ERROR_SOURCE,
                            "mapped\n", "out of bounds");
    expect_matches_vm(FINALIZER_SOURCE,
                      "1\ncleanup 1\n42\n1\n");
    expect_error_matches_vm(DEPTH_SOURCE, "7\n",
                            "recursion limit");
    expect_matches_vm(SORT_SOURCE, "1\n2\n3\n");
    expect_error_matches_vm(SORT_MUTATION_SOURCE, "",
                            "sort");

    TEST_ASSERT_EQUAL_UINT(baseline,
                           freya_runtime_live_objects());
}
