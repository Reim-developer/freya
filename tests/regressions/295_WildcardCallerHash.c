#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a parameter search for the payload a map
   or and_then callback is filled with scanned at most
   64 wildcard callers - callers whose callback the
   bytecode does not name - in program order, rescanning
   the same callers for every parameter slot. A hot
   caller standing after more than 64 such callers named
   no payload candidate, so the closure read out of the
   map result guard-missed into the shared call on every
   iteration, and every search paid the bounded rescan
   again. Each wildcard caller is now scanned once per
   provenance, its map, and_then, and CALL_VALUE sites
   are recorded and hashed by the callback they resolve
   to, and a search collects only its own sites, in
   program order, however many wildcard callers precede
   them. The native call count is the teeth: every hot
   loop below stands after 70 wildcard callers and
   entered a native frame per iteration before the index
   and enters none after it. A payload or callback
   swapped for one no filling named, an absent receiver,
   defer and error inside the callback, a finalizer
   queued by the receiver release, the recursion limit,
   a map inside a sort comparator, and a generator
   callback all match the VM exactly past the old bound. */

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
                             "wildcard site was not spliced");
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
#define ID_TYPE                                                        \
    "Function(IMMUTABLE VALUE " FN_TYPE ") RETURNS "                   \
    "IMMUTABLE VALUE " FN_TYPE
#define WRAP_TYPE                                                      \
    "Function(IMMUTABLE VALUE " FN_TYPE ") RETURNS "                   \
    "IMMUTABLE VALUE Maybe OF (" FN_TYPE ")"
#define HOT_FN                                                         \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "                  \
    "RETURNS IMMUTABLE VALUE integer THEN x * 3 + 1"
#define HOT2_FN                                                        \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "                  \
    "RETURNS IMMUTABLE VALUE integer THEN x * 5 + 2"
#define FALLBACK_FN                                                    \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "                  \
    "RETURNS IMMUTABLE VALUE integer THEN x + 7"
#define ID_FN                                                          \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE f: Fn) "                      \
    "RETURNS IMMUTABLE VALUE Fn THEN f"
#define WRAP_FN                                                        \
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE f: Fn) "                      \
    "RETURNS IMMUTABLE VALUE Maybe OF Fn THEN Some(f)"
#define FALLBACK_DECL                                                  \
    "\tIMMUTABLE VALUE VARIABLE fallback: Fn = " FALLBACK_FN "\n"
#define ID_DECL                                                        \
    "\tIMMUTABLE VALUE VARIABLE id: IdFn = " ID_FN "\n"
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

/* The body standing after 70 wildcard callers, each
   mapping through its own variable callback, or through
   a callback parameter every caller shares. */
static char source_buffer[65536];

static const char *past_bound(const char *body, int shared) {
    size_t used = 0;
    int at;
    used += (size_t)snprintf(source_buffer + used,
                             sizeof source_buffer - used,
                             "PRIVATE TYPE Fn = " FN_TYPE "\n"
                             "PRIVATE TYPE IdFn = " ID_TYPE "\n");
    for (at = 0; at < 70; at++) {
        if (shared) {
            used += (size_t)snprintf(
                source_buffer + used,
                sizeof source_buffer - used,
                "PRIVATE FUNCTION dummy%d(IMMUTABLE VALUE opt: "
                "Maybe OF Fn, IMMUTABLE VALUE id: IdFn) "
                "RETURNS IMMUTABLE VALUE integer:\n"
                "\tIMMUTABLE VALUE VARIABLE fallback: Fn = "
                FALLBACK_FN "\n"
                "\tRETURN opt.map(id).value_or(fallback)(1)\n"
                "END FUNCTION dummy%d\n",
                at, at);
        } else {
            used += (size_t)snprintf(
                source_buffer + used,
                sizeof source_buffer - used,
                "PRIVATE FUNCTION dummy%d(IMMUTABLE VALUE opt: "
                "Maybe OF Fn) RETURNS IMMUTABLE VALUE "
                "integer:\n"
                "\tIMMUTABLE VALUE VARIABLE id: IdFn = " ID_FN
                "\n"
                "\tIMMUTABLE VALUE VARIABLE fallback: Fn = "
                FALLBACK_FN "\n"
                "\tRETURN opt.map(id).value_or(fallback)(1)\n"
                "END FUNCTION dummy%d\n",
                at, at);
        }
    }
    used += (size_t)snprintf(source_buffer + used,
                             sizeof source_buffer - used,
                             "%s", body);
    TEST_ASSERT_TRUE(used < sizeof source_buffer);
    return source_buffer;
}

static void expect_hot_past_bound(const char *label,
                                  const char *body,
                                  const char *expected,
                                  size_t limit) {
    expect_hot(label, past_bound(body, 0), expected, limit);
}

static void expect_matches_past_bound(const char *body,
                                      const char *expected) {
    expect_matches_vm(past_bound(body, 0), expected);
}

/* A callback held in a variable, for both methods and
   both receivers, after the old bound. */
static const char *HOT_VAR_MAP_SOME_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n" ID_DECL,
    "opt.map(id)");
static const char *HOT_VAR_MAP_NONE_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = None\n"
    ID_DECL,
    "opt.map(id)");
static const char *HOT_VAR_AND_THEN_SOME_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: " WRAP_TYPE " = " WRAP_FN
    "\n",
    "opt.and_then(wrap)");
static const char *HOT_VAR_MAP_SUCCESS_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: Result OF Fn AND Fn"
    " = Success(" HOT_FN ")\n" ID_DECL,
    "res.map(id)");
static const char *HOT_VAR_MAP_FAILURE_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE res: Result OF Fn AND Fn"
    " = Failure(ANONYMOUS FUNCTION "
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
    "VALUE integer THEN x + 1000)\n" ID_DECL,
    "res.map(id)");

/* A callback a factory returns on every iteration. */
static const char *HOT_FACTORY_BODY =
    "PRIVATE FUNCTION make_id() RETURNS IMMUTABLE VALUE "
    "IdFn:\n"
    "\tRETURN " ID_FN "\n"
    "END FUNCTION make_id\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n" FALLBACK_DECL HOT_LOOP("opt.map(make_id())");

/* A callback passed as a parameter of the hot
   function: the wildcard caller is the hot function
   itself, standing after the bound, and its callback
   resolves through the parameter filling. */
static const char *HOT_PARAM_BODY =
    "PRIVATE FUNCTION run(IMMUTABLE VALUE id: IdFn) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n" FALLBACK_DECL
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
   at an unknown index, and two payloads alternating in
   the receiver array. */
static const char *HOT_CALLBACK_ARRAY_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n"
    "\tIMMUTABLE VALUE VARIABLE ids: ARRAY OF IdFn"
    " = ARRAY " ID_FN ", " ID_FN " END\n",
    "opt.map(ids AT (i % 2))");
static const char *HOT_RECEIVER_ARRAY_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opts: ARRAY OF (Maybe OF Fn)"
    " = ARRAY Some(" HOT_FN "), Some(" HOT2_FN ") END\n"
    ID_DECL,
    "(opts AT (i % 2)).map(id)");

/* A callback read out of a map get, and a variable
   callback chained into a second one. */
static const char *HOT_CALLBACK_GET_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO IdFn"
    " = Map OF string TO IdFn { \"hot\": " ID_FN " }\n",
    "opt.map(m.get(\"hot\").value_or(" ID_FN "))");
static const char *HOT_CHAIN_BODY = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n" ID_DECL,
    "opt.map(id).map(id)");

/* The payload filling named only by a CALL_VALUE in a
   wildcard caller past the bound: the map in that
   caller reads an absent receiver, so only the direct
   call of the callback with the hot closure fills its
   parameter. */
static const char *HOT_CALL_VALUE_BODY =
    "PRIVATE FUNCTION apply(IMMUTABLE VALUE id: IdFn, "
    "IMMUTABLE VALUE opt: Maybe OF Fn) RETURNS IMMUTABLE "
    "VALUE Fn:\n"
    "\tIMMUTABLE VALUE VARIABLE fallback: Fn = " FALLBACK_FN
    "\n"
    "\tprint(opt.map(id).value_or(fallback)(1))\n"
    "\tRETURN id(" HOT2_FN ")\n"
    "END FUNCTION apply\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE none_opt: Maybe OF Fn = None\n"
    "\tIMMUTABLE VALUE VARIABLE f: Fn = apply(" ID_FN
    ", none_opt)\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tBIND total + f(i % 97) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

/* A payload swapped for a closure no filling named, a
   callback rebound to a second identity, a nested
   Maybe, an absent callback result, and a generator
   callback the splice cannot take. */
static const char *EXACT_BODY =
    "PRIVATE GENERATOR FUNCTION seq(IMMUTABLE VALUE n: "
    "integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
    "\tYIELD n\n"
    "\tYIELD n + 1\n"
    "END FUNCTION seq\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tMUTABLE VALUE VARIABLE id: IdFn = " ID_FN "\n"
    "\tMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tBIND Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN "
    "x + 1000) TO opt\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tBIND " ID_FN " TO id\n"
    "\tBIND Some(" HOT_FN ") TO opt\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tBIND None TO opt\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tIMMUTABLE VALUE VARIABLE nested: Maybe OF (Maybe OF Fn)"
    " = Some(Some(" HOT_FN "))\n"
    "\tIMMUTABLE VALUE VARIABLE inner_id: Function"
    "(IMMUTABLE VALUE Maybe OF Fn) RETURNS IMMUTABLE "
    "VALUE Maybe OF Fn = ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE inner: Maybe OF Fn) RETURNS IMMUTABLE VALUE "
    "Maybe OF Fn THEN inner\n"
    "\tprint(nested.map(inner_id).value_or(None)"
    ".value_or(fallback)(2))\n"
    "\tIMMUTABLE VALUE VARIABLE drop: " WRAP_TYPE
    " = ANONYMOUS FUNCTION (IMMUTABLE VALUE f: Fn) "
    "RETURNS IMMUTABLE VALUE Maybe OF Fn THEN None\n"
    "\tBIND Some(" HOT_FN ") TO opt\n"
    "\tprint(opt.and_then(drop).value_or(fallback)(6))\n"
    "\tIMMUTABLE VALUE VARIABLE empty: Iterator OF integer"
    " = ARRAY 0 END.map(ANONYMOUS FUNCTION (IMMUTABLE "
    "VALUE x: integer) RETURNS IMMUTABLE VALUE integer "
    "THEN x)\n"
    "\tprint(Some(41).map(seq).value_or(empty)"
    ".take(2).sum())\n"
    "END FUNCTION main\n";

/* An absent receiver never calls a variable callback,
   and defer inside it runs on the present path in
   order. */
static const char *ORDER_BODY =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n"
    "\tIMMUTABLE VALUE VARIABLE none_opt: Maybe OF Fn = None\n"
    "\tIMMUTABLE VALUE VARIABLE id: IdFn = ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE f: Fn) RETURNS IMMUTABLE "
    "VALUE Fn:\n"
    "\t\tDEFER print(\"mapped\")\n"
    "\t\tRETURN f\n"
    "\tEND\n"
    "\tprint(opt.map(id).value_or(fallback)(10))\n"
    "\tprint(none_opt.map(id).value_or(fallback)(10))\n"
    "END FUNCTION main\n";

/* An error in a variable callback propagates for a
   present receiver with its defer. */
static const char *CALLBACK_ERROR_BODY =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some(" HOT_FN
    ")\n"
    "\tIMMUTABLE VALUE VARIABLE id: IdFn = ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE f: Fn) RETURNS IMMUTABLE "
    "VALUE Fn:\n"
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
static const char *FINALIZER_BODY =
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
   callback invocation. */
static const char *DEPTH_BODY =
    "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\tIMMUTABLE VALUE VARIABLE bump: Fn = ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE x: integer) RETURNS "
    "IMMUTABLE VALUE integer THEN x + 1\n"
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
static const char *SORT_BODY =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer"
    " = ARRAY 3, 1, 2 END\n"
    "\tIMMUTABLE VALUE VARIABLE bump: Fn = ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE n: integer) RETURNS "
    "IMMUTABLE VALUE integer THEN n * 10\n"
    "\txs.sort(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE "
    "bump (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE "
    "b: integer) RETURNS IMMUTABLE VALUE integer THEN "
    "Some(a).map(bump).value_or(0)"
    " - Some(b).map(bump).value_or(0))\n"
    "\tprint(xs AT 0)\n"
    "\tprint(xs AT 1)\n"
    "\tprint(xs AT 2)\n"
    "END FUNCTION main\n";
static const char *SORT_MUTATION_BODY =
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

/* Every wildcard caller maps through the same callback
   parameter, filled with the hot identity at every call
   site, before the hot caller maps through it too. */
static void expect_shared_callback(void) {
    static char body[16384];
    size_t used = 0;
    int at;
    used += (size_t)snprintf(
        body + used, sizeof body - used,
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some("
        HOT_FN ")\n" FALLBACK_DECL ID_DECL
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n");
    for (at = 0; at < 70; at++) {
        used += (size_t)snprintf(
            body + used, sizeof body - used,
            "\tBIND total + dummy%d(opt, id) TO total\n", at);
    }
    used += (size_t)snprintf(
        body + used, sizeof body - used,
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + opt.map(id).value_or(fallback)"
        "(i %% 97) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_TRUE(used < sizeof body);
    /* 70 dummy calls at 4 each, plus the hot loop. */
    expect_hot("shared callback past bound",
               past_bound(body, 1), "2898147\n", 2000);
}

/* One caller holding a hundred wildcard sites through
   the shared callback, called once before the hot
   loop: the sites collect in site order and the loop
   still splices. */
static void expect_many_sites(void) {
    static char body[16384];
    size_t used = 0;
    int at;
    used += (size_t)snprintf(
        body + used, sizeof body - used,
        "PRIVATE FUNCTION many(IMMUTABLE VALUE opt: "
        "Maybe OF Fn, IMMUTABLE VALUE id: IdFn) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE fallback: Fn = "
        FALLBACK_FN "\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n");
    for (at = 0; at < 100; at++) {
        used += (size_t)snprintf(
            body + used, sizeof body - used,
            "\tBIND total + opt.map(id).value_or(fallback)(1)"
            " TO total\n");
    }
    used += (size_t)snprintf(
        body + used, sizeof body - used,
        "\tRETURN total\n"
        "END FUNCTION many\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = Some("
        HOT_FN ")\n" FALLBACK_DECL ID_DECL
        "\tMUTABLE VALUE VARIABLE total: integer = "
        "many(opt, id)\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + opt.map(id).value_or(fallback)"
        "(i %% 97) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_TRUE(used < sizeof body);
    /* 100 sites at 4 each, plus the hot loop. */
    expect_hot_past_bound("many sites past bound", body,
                          "2898267\n", 2000);
}

void test_regression_295_wildcard_caller_hash(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Every present loop entered one native frame per
       iteration for the shared call before the index;
       the factory loop keeps its factory frame. Absent
       loops call no callback. */
    expect_hot_past_bound("map variable Some past bound",
                          HOT_VAR_MAP_SOME_BODY, "2897867\n",
                          2000);
    expect_hot_past_bound("map variable None past bound",
                          HOT_VAR_MAP_NONE_BODY, "1099289\n",
                          2000);
    expect_hot_past_bound("and_then variable Some past bound",
                          HOT_VAR_AND_THEN_SOME_BODY,
                          "2897867\n", 2000);
    expect_hot_past_bound("map variable Success past bound",
                          HOT_VAR_MAP_SUCCESS_BODY,
                          "2897867\n", 2000);
    expect_hot_past_bound("map variable Failure past bound",
                          HOT_VAR_MAP_FAILURE_BODY,
                          "1099289\n", 2000);
    expect_hot_past_bound("map factory callback past bound",
                          HOT_FACTORY_BODY, "2897867\n", 30000);
    expect_hot_past_bound("map parameter callback past bound",
                          HOT_PARAM_BODY, "2897867\n", 2000);
    expect_hot_past_bound("map callback array past bound",
                          HOT_CALLBACK_ARRAY_BODY, "2897867\n",
                          2000);
    expect_hot_past_bound("map receiver array past bound",
                          HOT_RECEIVER_ARRAY_BODY, "3867165\n",
                          2000);
    expect_hot_past_bound("map callback map get past bound",
                          HOT_CALLBACK_GET_BODY, "2897867\n",
                          2000);
    expect_hot_past_bound("map variable chain past bound",
                          HOT_CHAIN_BODY, "2897867\n", 2000);
    expect_hot_past_bound("call value filling past bound",
                          HOT_CALL_VALUE_BODY, "8\n4836445\n",
                          2000);
    expect_shared_callback();
    expect_many_sites();
    expect_matches_past_bound(EXACT_BODY,
                              "31\n1010\n31\n17\n7\n13\n83\n");
    expect_matches_past_bound(ORDER_BODY, "mapped\n31\n17\n");
    expect_error_matches_vm(past_bound(CALLBACK_ERROR_BODY, 0),
                            "mapped\n", "out of bounds");
    expect_matches_past_bound(FINALIZER_BODY,
                              "1\ncleanup 1\n42\n1\n");
    expect_error_matches_vm(past_bound(DEPTH_BODY, 0), "7\n",
                            "recursion limit");
    expect_matches_past_bound(SORT_BODY, "1\n2\n3\n");
    expect_error_matches_vm(past_bound(SORT_MUTATION_BODY, 0),
                            "", "sort");

    TEST_ASSERT_EQUAL_UINT(baseline,
                           freya_runtime_live_objects());
}
