#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: mixed borrowed paths took the shared helper on
   every access. A struct array read is LOAD_PATH [index, field]
   and an enum match binding is LOAD_PATH [payload] (with
   [payload, field] for a struct payload), but the general JIT
   emitters only inlined field-only walks and a single index
   step, so the two hottest collection shapes paid a helper
   entry, with its stack synchronization and finalizer drains,
   per element while a plain integer array read stayed inline.
   The emitters now walk mixed index, field, and payload steps
   inline on x86-64 and ARM64, borrowing every intermediate
   slot from the root local and retaining only the final
   value, with kind and bounds checks falling back to the
   shared handler so diagnostics keep their exact span and
   wording. ENUM_TAG, ENUM_PAYLOAD, and FIELD_LOAD are inline
   beside them. The teeth are the helper-call bound on the hot
   program: reverting any of these walks to the helper puts
   thousands of entries back. Semantics are locked beside it:
   nested payloads holding a structure, a string, and another
   enum, an index-field-index read, a reference field read
   through its cell with mutation visible through an alias, a
   self-referential cycle read through mixed steps and
   collected, and a bounds error keeping its exact diagnostic
   in both engines. */

static const char *HOT_SOURCE =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "PRIVATE ENUMERATION Shape:\n"
    "\tCircle(integer)\n"
    "\tSquare(integer)\n"
    "\tUnit\n"
    "END ENUMERATION Shape\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE points: ARRAY OF Point = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE shapes: ARRAY OF Shape = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 100:\n"
    "\t\tpoints.push(NEW Point(x: i, y: i * 2))\n"
    "\t\tIF i % 3 EQUAL 0:\n"
    "\t\t\tshapes.push(Shape::Circle(i))\n"
    "\t\tELSE IF i % 3 EQUAL 1:\n"
    "\t\t\tshapes.push(Shape::Square(i))\n"
    "\t\tELSE:\n"
    "\t\t\tshapes.push(Shape::Unit)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
    "\tWHILE round LESS THAN 40:\n"
    "\t\tBIND 0 TO i\n"
    "\t\tWHILE i LESS THAN 100:\n"
    "\t\t\tBIND total + (points AT i).x + (points AT i).y TO total\n"
    "\t\t\tBIND total + MATCH shapes AT i { CASE Circle(IMMUTABLE VALUE r) THEN r, CASE Square(IMMUTABLE VALUE s) THEN s * 2, CASE Unit THEN 1 } TO total\n"
    "\t\t\tBIND i + 1 TO i\n"
    "\t\tEND\n"
    "\t\tBIND round + 1 TO round\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *SEMANTICS_SOURCE =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "END STRUCTURE Inner\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tBoxed(Inner)\n"
    "\tNamed(string)\n"
    "\tNested(Maybe OF Inner)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "PRIVATE STRUCTURE Row:\n"
    "\tPUBLIC MUTABLE VALUE FIELD cells: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE REFERENCE FIELD link: Inner\n"
    "END STRUCTURE Row\n"
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "PRIVATE FUNCTION describe(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Boxed(IMMUTABLE VALUE inner) THEN inner.x + len(inner.name), CASE Named(IMMUTABLE VALUE name) THEN len(name), CASE Nested(IMMUTABLE VALUE maybe) THEN MATCH maybe { CASE Some(IMMUTABLE VALUE inner) THEN inner.x, CASE None THEN 0 }, CASE Empty THEN 0 }\n"
    "END FUNCTION describe\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE inner: Inner = NEW Inner(x: 10, name: \"abc\")\n"
    "\tMUTABLE VALUE VARIABLE wraps: ARRAY OF Wrap = ARRAY Wrap::Boxed(inner), Wrap::Named(\"hello\"), Wrap::Nested(Some(NEW Inner(x: 7, name: \"n\"))), Wrap::Nested(None), Wrap::Empty END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tWHILE i LESS THAN 5:\n"
    "\t\tBIND total + describe(wraps AT i) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tMUTABLE VALUE VARIABLE rows: ARRAY OF Row = ARRAY NEW Row(cells: ARRAY 1, 2, 3 END, link: inner), NEW Row(cells: ARRAY 4, 5, 6 END, link: inner) END\n"
    "\tIMMUTABLE REFERENCE VARIABLE alias: ARRAY OF Row = rows\n"
    "\tprint((rows AT 1).cells AT 2)\n"
    "\tprint((alias AT 0).link.x)\n"
    "\tBIND 42 TO inner.x\n"
    "\tprint((rows AT 0).link.x)\n"
    "\tBIND 9 TO (rows AT 0).cells AT 1\n"
    "\tprint((alias AT 0).cells AT 1)\n"
    "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
    "\tMUTABLE VALUE VARIABLE b: SHARED ARRAY OF Node = ARRAY NEW Node(items: a, value: 2) END AS SHARED ARRAY OF Node\n"
    "\tBIND b TO a AT 0.items\n"
    "\tprint((a AT 0).items AT 0.value)\n"
    "\tprint((b AT 0).value)\n"
    "END FUNCTION main\n";

static const char *BOUNDS_SOURCE =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "END STRUCTURE Point\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE points: ARRAY OF Point = ARRAY NEW Point(x: 1), NEW Point(x: 2) END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 5\n"
    "\tprint((points AT i).x)\n"
    "END FUNCTION main\n";

static void assert_same_as_vm(const char *source, int status,
                              const char *output) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    if (output != NULL) {
        TEST_ASSERT_EQUAL_STRING(output, jit.output);
    }
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

void test_regression_200_jit_load_path_borrow(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult hot = run_source_options(HOT_SOURCE, 1, 1);
    RunResult hot_vm = run_source_options(HOT_SOURCE, 0, 1);
    RunResult bounds = run_source_options(BOUNDS_SOURCE, 1, 1);
    RunResult bounds_vm = run_source_options(BOUNDS_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    /* Per round: points sum 3 * (0 + ... + 99) = 14850;
       shapes sum over i in 0..99 of i (i%3=0), 2i (i%3=1),
       1 (i%3=2). Forty rounds. */
    TEST_ASSERT_EQUAL_STRING("792000\n", hot.output);
    TEST_ASSERT_EQUAL_INT(hot_vm.status, hot.status);
    TEST_ASSERT_EQUAL_STRING(hot_vm.output, hot.output);
    TEST_ASSERT_EQUAL_STRING(hot_vm.diagnostics,
                             hot.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(hot.stats.jit_compiled >= 1,
                             "hot load path did not compile");
    /* The 200 array pushes and the print are the helper
       entries left; a helper walk would add thousands. */
    {
        char message[96];
        snprintf(message, sizeof message,
                 "mixed load path regressed to the helper: "
                 "%zu helper calls",
                 hot.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_helper_calls < 300, message);
    }
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
#endif
    assert_same_as_vm(SEMANTICS_SOURCE, 0,
                      "25\n6\n10\n42\n9\n2\n2\n");
    TEST_ASSERT_EQUAL_INT(1, bounds.status);
    TEST_ASSERT_EQUAL_INT(bounds_vm.status, bounds.status);
    TEST_ASSERT_EQUAL_STRING(bounds_vm.output, bounds.output);
    TEST_ASSERT_EQUAL_STRING(bounds_vm.diagnostics,
                             bounds.diagnostics);
    TEST_ASSERT_NOT_NULL(strstr(
        bounds.diagnostics,
        "array index 5 is out of bounds for length 2"));
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
