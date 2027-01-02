#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the receiver payload filled the parameter
   of a Maybe or Result map or and_then callback only
   when a literal or named callback stood immediately
   before the core method, because the filling-site
   index named no other callback. A callback reached
   through a variable, a factory, a parameter, or a
   container read therefore named no payload candidate
   when it returned its parameter or a Some or Success
   wrapping it, and the closure read out of the result
   guard-missed into the shared helper on every present
   call. Every map or and_then site now indexes as a
   filling site - targeted when the bytecode names the
   callback, wildcard otherwise - and a parameter
   search verifies each wildcard site against the
   callback it actually names, through the wildcard
   hash index. The guards remain the authority: a
   payload swapped for a closure no filling named
   guard-misses with exact results, an absent receiver
   never calls the callback, a caller past the old
   wildcard bound names its payload, and error and
   defer inside the callback match the VM exactly. The
   native call count is the teeth: a present hot loop
   enters a native frame for the callback itself, and
   without the wildcard site it enters a second one
   for the shared call on every iteration. */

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

/* A callback held in a variable, for both methods and
   both receivers. */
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

/* A callback a factory returns on every iteration. */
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
   at an unknown index: each names the payload. */
static const char *HOT_CALLBACK_ARRAY_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tIMMUTABLE VALUE VARIABLE ids: ARRAY OF (" ID_TYPE
    ") = ARRAY " ID_FN ", " ID_FN " END\n",
    "opt.map(ids AT (i % 2))");

/* A callback read out of a map get, with a second
   identity as the value_or default. */
static const char *HOT_CALLBACK_GET_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO ("
    ID_TYPE ") = Map OF string TO (" ID_TYPE ") "
    "{ \"hot\": " ID_FN " }\n",
    "opt.map(m.get(\"hot\").value_or(" ID_FN "))");

/* Eight Failure elements behind one Success, read at
   an unknown index and mapped through a variable
   callback: present contributions still merge before
   absent ones. */
#define FAILURE_ELEM(N)                                                \
    ", Failure(ANONYMOUS FUNCTION "                                    \
    "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "                  \
    "VALUE integer THEN x + 100" #N ")"
static const char *HOT_CROWD_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE results: ARRAY OF ("
    RESULT_FN ") = ARRAY Success(" HOT_FN ")"
    FAILURE_ELEM(1) FAILURE_ELEM(2) FAILURE_ELEM(3)
        FAILURE_ELEM(4) FAILURE_ELEM(5) FAILURE_ELEM(6)
            FAILURE_ELEM(7) FAILURE_ELEM(8) " END\n" ID_DECL,
    "(results AT (i % 2)).map(id)");

/* A variable callback chained into a literal one. */
static const char *HOT_CHAIN_SOURCE = HOT_MAIN(
    "\tIMMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n" ID_DECL,
    "opt.map(id).map(" ID_FN ")");

/* A payload swapped for a closure no filling named, a
   callback variable rebound to a second identity, a
   nested Maybe, an absent callback result, and a
   scalar map through a variable callback: exact
   results throughout. */
static const char *EXACT_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    FALLBACK_DECL
    "\tMUTABLE VALUE VARIABLE id: " ID_TYPE " = " ID_FN "\n"
    "\tMUTABLE VALUE VARIABLE opt: " MAYBE_FN
    " = Some(" HOT_FN ")\n"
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
    "\tIMMUTABLE VALUE VARIABLE bump: Function(IMMUTABLE "
    "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
    "ANONYMOUS FUNCTION (IMMUTABLE VALUE n: integer) "
    "RETURNS IMMUTABLE VALUE integer THEN n + 1\n"
    "\tprint(Some(41).map(bump).value_or(7))\n"
    "\tIMMUTABLE VALUE VARIABLE none_int: Maybe OF integer"
    " = None\n"
    "\tprint(none_int.map(bump).value_or(7))\n"
    "END FUNCTION main\n";

/* An absent receiver never calls a variable callback,
   and defer inside it runs on the present path in
   order. */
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
    "END FUNCTION main\n";

/* An error in a variable callback propagates for a
   present receiver with its defer. */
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

/* More wildcard callers than the old bounded search
   scanned, each mapping through its own variable
   callback, before the hot caller: the hash index
   names the hot payload and the loop splices. */
static void expect_wildcard_bound(void) {
    static char source[65536];
    size_t used = 0;
    int at;
    used += (size_t)snprintf(
        source + used, sizeof source - used,
        "PRIVATE TYPE Fn = " FN_TYPE "\n"
        "PRIVATE TYPE IdFn = " ID_TYPE "\n");
    for (at = 0; at < 70; at++) {
        used += (size_t)snprintf(
            source + used, sizeof source - used,
            "PRIVATE FUNCTION dummy%d(IMMUTABLE VALUE opt: "
            "Maybe OF Fn) RETURNS IMMUTABLE VALUE integer:\n"
            "\tIMMUTABLE VALUE VARIABLE id: IdFn = "
            "ANONYMOUS FUNCTION (IMMUTABLE VALUE f: Fn) "
            "RETURNS IMMUTABLE VALUE Fn THEN f\n"
            "\tIMMUTABLE VALUE VARIABLE fallback: Fn = "
            "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
            "RETURNS IMMUTABLE VALUE integer THEN x + 7\n"
            "\tRETURN opt.map(id).value_or(fallback)(1)\n"
            "END FUNCTION dummy%d\n",
            at, at);
    }
    used += (size_t)snprintf(
        source + used, sizeof source - used,
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE opt: Maybe OF Fn = "
        "Some(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
        "integer) RETURNS IMMUTABLE VALUE integer THEN "
        "x * 3 + 1)\n"
        "\tIMMUTABLE VALUE VARIABLE fallback: Fn = "
        "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer THEN x + 7\n"
        "\tIMMUTABLE VALUE VARIABLE id: IdFn = ANONYMOUS "
        "FUNCTION (IMMUTABLE VALUE f: Fn) RETURNS "
        "IMMUTABLE VALUE Fn THEN f\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n");
    for (at = 0; at < 70; at++) {
        used += (size_t)snprintf(
            source + used, sizeof source - used,
            "\tBIND total + dummy%d(opt) TO total\n", at);
    }
    used += (size_t)snprintf(
        source + used, sizeof source - used,
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + opt.map(id).value_or(fallback)"
        "(i %% 97) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_TRUE(used < sizeof source);
    /* 70 dummy calls at 4 each, plus the hot loop. */
    expect_hot("wildcard past bound", source, "2898147\n",
               2000);
}

void test_regression_291_callback_variable_provenance(void) {
    size_t baseline = freya_runtime_live_objects();

    /* A present loop enters one native frame per
       iteration for the callback itself; without the
       wildcard site the shared call enters a second.
       An absent loop calls no callback and splices
       the default. A chained loop enters one frame
       per callback. */
    expect_hot("map variable Some", HOT_VAR_MAP_SOME_SOURCE,
               "2897867\n", 30000);
    expect_hot("map variable None", HOT_VAR_MAP_NONE_SOURCE,
               "1099289\n", 2000);
    expect_hot("and_then variable Some",
               HOT_VAR_AND_THEN_SOME_SOURCE, "2897867\n",
               30000);
    expect_hot("map variable Success",
               HOT_VAR_MAP_SUCCESS_SOURCE, "2897867\n", 30000);
    expect_hot("map variable Failure",
               HOT_VAR_MAP_FAILURE_SOURCE, "1099289\n", 2000);
    expect_hot("and_then variable Success",
               HOT_VAR_AND_THEN_SUCCESS_SOURCE, "2897867\n",
               30000);
    /* The factory loop enters two native frames per
       iteration, the factory and the callback; without
       the wildcard site the shared call enters a
       third. */
    expect_hot("map factory callback", HOT_FACTORY_SOURCE,
               "2897867\n", 50000);
    expect_hot("map parameter callback", HOT_PARAM_SOURCE,
               "2897867\n", 30000);
    expect_hot("map callback array",
               HOT_CALLBACK_ARRAY_SOURCE, "2897867\n", 30000);
    expect_hot("map callback map get",
               HOT_CALLBACK_GET_SOURCE, "2897867\n", 30000);
    expect_hot("map variable Failure crowd",
               HOT_CROWD_SOURCE, "1998569\n", 30000);
    expect_hot("map variable chain", HOT_CHAIN_SOURCE,
               "2897867\n", 50000);
    expect_matches_vm(EXACT_SOURCE,
                      "31\n1010\n31\n17\n7\n13\n42\n7\n");
    expect_matches_vm(ORDER_SOURCE,
                      "mapped\n31\n17\n");
    expect_error_matches_vm(CALLBACK_ERROR_SOURCE,
                            "mapped\n", "out of bounds");
    expect_wildcard_bound();

    TEST_ASSERT_EQUAL_UINT(baseline,
                           freya_runtime_live_objects());
}
