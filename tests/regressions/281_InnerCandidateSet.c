#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a trait method delegating to a dynamic
   field named only the first filling's inner type, so a
   second outer value whose inner field held a different
   concrete type guard-missed the inner splice into the
   shared dynamic helper on every call, however often
   that inner type filled the field. A place read now
   merges the element of every filling into one
   candidate set, ordered and selected by filling
   frequency like every other guarded candidate, and
   place descriptors compare recursively so repeated
   constructions of the same outer value coalesce into
   one frequent filling instead of spending a guard
   each and crowding a different inner type out of the
   eight. The set survives a factory return, an array
   element read at a variable index, and an upcast. The
   guards remain the authority: an inner value swapped
   for a type no filling named guard-misses into the
   shared path with exact results, a frequent ninth
   inner type takes the guard of the least frequent
   earlier type, and error and defer behavior inside
   the second guard matches the VM exactly. The native
   call count is the teeth: the hot loops enter a
   native frame per inner call without the set and do
   not with it. */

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
                             "candidate set was not spliced");
    snprintf(message, sizeof message,
             "%s: inner call still entered native "
             "frames: %zu calls",
             label, jit.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 10,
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

static void append_text(char *source, size_t capacity,
                        const char *text) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length, "%s", text);
}

static void append_trait(char *source, size_t capacity) {
    append_text(source, capacity,
                "PRIVATE TRAIT Bump:\n"
                "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
                "SELF) RETURNS IMMUTABLE VALUE integer\n"
                "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
                "SELF) RETURNS IMMUTABLE VALUE integer\n"
                "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: "
                "SELF, MUTABLE VALUE next: SHARED DYNAMIC "
                "Bump) RETURNS IMMUTABLE VALUE integer\n"
                "END TRAIT Bump\n");
}

/* One structure S<step> implementing Bump by stepping
   its counter by step. */
static void append_type(char *source, size_t capacity,
                        int step) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "PRIVATE STRUCTURE S%d:\n"
             "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
             "END STRUCTURE S%d\n"
             "IMPLEMENT Bump FOR S%d:\n"
             "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
             "S%d) RETURNS IMMUTABLE VALUE integer:\n"
             "\t\tBIND SELF.n + %d TO SELF.n\n"
             "\t\tRETURN SELF.n\n"
             "\tEND FUNCTION bump\n"
             "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
             "S%d) RETURNS IMMUTABLE VALUE integer:\n"
             "\t\tRETURN SELF.n\n"
             "\tEND FUNCTION get\n"
             "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: "
             "S%d, MUTABLE VALUE next: SHARED DYNAMIC "
             "Bump) RETURNS IMMUTABLE VALUE integer:\n"
             "\t\tRETURN SELF.n\n"
             "\tEND FUNCTION swap\n"
             "END IMPLEMENT S%d\n",
             step, step, step, step, step, step, step, step);
}

static void append_outer(char *source, size_t capacity) {
    append_text(
        source, capacity,
        "PRIVATE STRUCTURE Outer:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Bump FOR Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
        "Outer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 1000 + SELF.inner.get()\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: "
        "Outer, MUTABLE VALUE next: SHARED DYNAMIC Bump) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND next TO SELF.inner\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION swap\n"
        "END IMPLEMENT Outer\n");
}

static void append_run(char *source, size_t capacity) {
    append_text(
        source, capacity,
        "PRIVATE FUNCTION run(MUTABLE VALUE item: SHARED "
        "DYNAMIC Bump, IMMUTABLE VALUE count: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN count:\n"
        "\t\tBIND total + item.bump() TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION run\n");
}

/* Appends one outer variable holding an S<step> inner. */
static void append_outer_var(char *source, size_t capacity,
                             const char *name, int step) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "\tMUTABLE VALUE VARIABLE %s: SHARED DYNAMIC "
             "Bump = NEW Outer(n: 0, inner: NEW S%d(n: 0) "
             "AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
             "Bump\n",
             name, step);
}

void test_regression_281_inner_candidate_set(void) {
    size_t baseline = freya_runtime_live_objects();

    /* The second and third outer values, each holding a
       different inner type than the first filling named,
       splice their inner calls behind chained guards. */
    {
        static char source[32768];
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_type(source, sizeof source, 1);
        append_type(source, sizeof source, 10);
        append_type(source, sizeof source, 100);
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n");
        append_outer_var(source, sizeof source, "a", 1);
        append_outer_var(source, sizeof source, "b", 10);
        append_outer_var(source, sizeof source, "c", 100);
        append_text(source, sizeof source,
                    "\tprint(run(a, 20000))\n"
                    "\tprint(a.get())\n"
                    "\tprint(run(b, 20000))\n"
                    "\tprint(b.get())\n"
                    "\tprint(run(c, 20000))\n"
                    "\tprint(c.get())\n"
                    "END FUNCTION main\n");
        expect_hot("second and third inner", source,
                   "1333533340000\n"
                   "200010020000\n"
                   "13335333400000\n"
                   "2000100200000\n"
                   "133353334000000\n"
                   "20001002000000\n");
    }

    /* Nine constructions of the same outer value
       coalesce into one frequent filling, so the tenth
       construction, holding a different inner type,
       still names its inner candidate. */
    {
        static char source[32768];
        char line[128];
        int i;
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_type(source, sizeof source, 1);
        append_type(source, sizeof source, 10);
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n");
        for (i = 1; i <= 9; i++) {
            snprintf(line, sizeof line, "a%d", i);
            append_outer_var(source, sizeof source, line, 1);
        }
        append_outer_var(source, sizeof source, "b", 10);
        append_text(source, sizeof source,
                    "\tprint(run(b, 20000))\n"
                    "\tprint(b.get())\n");
        for (i = 1; i <= 9; i++) {
            size_t length = strlen(source);
            snprintf(source + length, sizeof source - length,
                     "\tprint(run(a%d, 10))\n", i);
        }
        append_text(source, sizeof source, "END FUNCTION main\n");
        expect_hot("coalesced outer fillings", source,
                   "13335333400000\n"
                   "2000100200000\n"
                   "220\n220\n220\n220\n220\n"
                   "220\n220\n220\n220\n");
    }

    /* A frequent ninth inner type takes the guard of
       the least frequent earlier type; the evicted
       eighth type still runs exactly through the shared
       path. */
    {
        static char source[65536];
        char line[128];
        int i;
        int variant;
        for (variant = 0; variant < 2; variant++) {
            source[0] = '\0';
            append_trait(source, sizeof source);
            for (i = 1; i <= 9; i++) {
                append_type(source, sizeof source, i);
            }
            append_outer(source, sizeof source);
            append_run(source, sizeof source);
            append_text(source, sizeof source,
                        "PRIVATE FUNCTION main() RETURNS "
                        "IMMUTABLE VALUE void:\n");
            for (i = 1; i <= 8; i++) {
                snprintf(line, sizeof line, "o%d", i);
                append_outer_var(source, sizeof source, line,
                                 i);
            }
            append_outer_var(source, sizeof source, "p1", 9);
            append_outer_var(source, sizeof source, "p2", 9);
            append_outer_var(source, sizeof source, "p3", 9);
            if (variant == 0) {
                append_text(source, sizeof source,
                            "\tprint(run(p1, 20000))\n"
                            "\tprint(p1.get())\n");
                for (i = 1; i <= 7; i++) {
                    size_t length = strlen(source);
                    snprintf(source + length,
                             sizeof source - length,
                             "\tprint(run(o%d, 10))\n", i);
                }
                append_text(source, sizeof source,
                            "\tprint(o8.swap(NEW S9(n: 0) AS "
                            "SHARED DYNAMIC Bump))\n"
                            "\tprint(run(p2, 10))\n"
                            "\tprint(run(p3, 10))\n"
                            "END FUNCTION main\n");
                expect_hot("frequent ninth inner", source,
                           "12001800060000\n"
                           "1800090180000\n"
                           "220\n440\n660\n880\n"
                           "1100\n1320\n1540\n0\n"
                           "1980\n1980\n");
            } else {
                append_text(source, sizeof source,
                            "\tprint(run(o8, 20000))\n"
                            "\tprint(o8.get())\n"
                            "\tprint(run(p1, 10))\n"
                            "\tprint(run(o1, 10))\n"
                            "END FUNCTION main\n");
                expect_matches_vm(source,
                                  "10668266720000\n"
                                  "1600080160000\n"
                                  "1980\n"
                                  "220\n");
            }
        }
    }

    /* An inner value swapped for a type no filling named
       guard-misses every guard with exact results, and
       swapping back to a named type hits again. */
    {
        static char source[32768];
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_type(source, sizeof source, 1);
        append_type(source, sizeof source, 10);
        append_type(source, sizeof source, 100);
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n");
        append_outer_var(source, sizeof source, "a", 1);
        append_outer_var(source, sizeof source, "b", 10);
        append_text(
            source, sizeof source,
            "\tprint(run(a, 20000))\n"
            "\tprint(run(b, 20000))\n"
            "\tprint(a.swap(NEW S100(n: 0) AS SHARED "
            "DYNAMIC Bump))\n"
            "\tprint(run(a, 3))\n"
            "\tprint(a.get())\n"
            "\tprint(a.swap(NEW S1(n: 7) AS SHARED "
            "DYNAMIC Bump))\n"
            "\tprint(run(a, 3))\n"
            "\tprint(a.get())\n"
            "END FUNCTION main\n");
        expect_matches_vm(source,
                          "1333533340000\n"
                          "13335333400000\n"
                          "200010000\n"
                          "600031000\n"
                          "200010600300\n"
                          "200010600\n"
                          "600031852\n"
                          "200010627010\n");
    }

    /* A factory returning either outer value by branch
       names both inner types through its return set. */
    {
        static char source[32768];
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_type(source, sizeof source, 1);
        append_type(source, sizeof source, 10);
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(
            source, sizeof source,
            "PRIVATE FUNCTION make(IMMUTABLE VALUE kind: "
            "integer) RETURNS IMMUTABLE VALUE SHARED "
            "DYNAMIC Bump:\n"
            "\tIF kind EQUAL 1:\n"
            "\t\tRETURN NEW Outer(n: 0, inner: NEW S1(n: "
            "0) AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "\tEND\n"
            "\tRETURN NEW Outer(n: 0, inner: NEW S10(n: 0) "
            "AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "END FUNCTION make\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE a: SHARED DYNAMIC "
            "Bump = make(1)\n"
            "\tMUTABLE VALUE VARIABLE b: SHARED DYNAMIC "
            "Bump = make(2)\n"
            "\tprint(run(a, 20000))\n"
            "\tprint(run(b, 20000))\n"
            "\tprint(a.get())\n"
            "\tprint(b.get())\n"
            "END FUNCTION main\n");
        expect_hot("factory inner set", source,
                   "1333533340000\n"
                   "13335333400000\n"
                   "200010020000\n"
                   "2000100200000\n");
    }

    /* An array of outer values read at a variable index
       names every element, and each element's inner
       type, behind the guards. */
    {
        static char source[32768];
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_type(source, sizeof source, 1);
        append_type(source, sizeof source, 10);
        append_outer(source, sizeof source);
        append_text(
            source, sizeof source,
            "PRIVATE FUNCTION run_items(MUTABLE VALUE "
            "items: ARRAY OF (SHARED DYNAMIC Bump), "
            "IMMUTABLE VALUE count: integer) RETURNS "
            "IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE idx: integer = 0\n"
            "\tWHILE i LESS THAN count:\n"
            "\t\tBIND i % 2 TO idx\n"
            "\t\tBIND total + (items AT idx).bump() TO "
            "total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run_items\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n");
        append_outer_var(source, sizeof source, "a", 1);
        append_outer_var(source, sizeof source, "b", 10);
        append_text(
            source, sizeof source,
            "\tMUTABLE VALUE VARIABLE items: ARRAY OF "
            "(SHARED DYNAMIC Bump) = ARRAY a, b END\n"
            "\tprint(run_items(items, 20000))\n"
            "\tprint(a.get())\n"
            "\tprint(b.get())\n"
            "END FUNCTION main\n");
        expect_hot("array element set", source,
                   "1833883370000\n"
                   "50005010000\n"
                   "500050100000\n");
    }

    /* An upcast of a value filled with two concrete
       types names both methods behind the guards. */
    {
        static char source[32768];
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE TRAIT NamedBump: Bump:\n"
                    "\tPUBLIC FUNCTION name(IMMUTABLE VALUE "
                    "SELF: SELF) RETURNS IMMUTABLE VALUE "
                    "string\n"
                    "END TRAIT NamedBump\n");
        append_type(source, sizeof source, 1);
        append_type(source, sizeof source, 10);
        append_text(
            source, sizeof source,
            "IMPLEMENT NamedBump FOR S1:\n"
            "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: "
            "S1) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN \"one\"\n"
            "\tEND FUNCTION name\n"
            "END IMPLEMENT S1\n"
            "IMPLEMENT NamedBump FOR S10:\n"
            "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: "
            "S10) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN \"ten\"\n"
            "\tEND FUNCTION name\n"
            "END IMPLEMENT S10\n"
            "PRIVATE FUNCTION run_named(MUTABLE VALUE "
            "item: SHARED DYNAMIC NamedBump, IMMUTABLE "
            "VALUE count: integer) RETURNS IMMUTABLE "
            "VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE up: SHARED DYNAMIC "
            "Bump = item AS SHARED DYNAMIC Bump\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN count:\n"
            "\t\tBIND total + up.bump() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run_named\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE a: SHARED DYNAMIC "
            "NamedBump = NEW S1(n: 0) AS SHARED DYNAMIC "
            "NamedBump\n"
            "\tMUTABLE VALUE VARIABLE b: SHARED DYNAMIC "
            "NamedBump = NEW S10(n: 0) AS SHARED DYNAMIC "
            "NamedBump\n"
            "\tprint(run_named(a, 20000))\n"
            "\tprint(run_named(b, 20000))\n"
            "\tprint(a.name())\n"
            "\tprint(b.name())\n"
            "END FUNCTION main\n");
        expect_hot("upcast set", source,
                   "200010000\n"
                   "2000100000\n"
                   "one\n"
                   "ten\n");
    }

    /* An error inside the second inner type, after its
       mutation, leaves the alias reading the state the
       VM leaves - the erroring mutation discarded with
       the writeback - finalizer included. */
    {
        static char source[32768];
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_type(source, sizeof source, 1);
        append_text(
            source, sizeof source,
            "PRIVATE STRUCTURE Bad:\n"
            "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
            "END STRUCTURE Bad\n"
            "IMPLEMENT Bump FOR Bad:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            "Bad) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND SELF.n + 10 TO SELF.n\n"
            "\t\tIF SELF.n EQUAL 200000:\n"
            "\t\t\tRETURN 10 / (SELF.n - 200000)\n"
            "\t\tEND\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION bump\n"
            "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
            "Bad) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION get\n"
            "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: "
            "Bad, MUTABLE VALUE next: SHARED DYNAMIC "
            "Bump) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION swap\n"
            "END IMPLEMENT Bad\n");
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(
            source, sizeof source,
            "PRIVATE GENERATOR FUNCTION watch(MUTABLE "
            "VALUE alias: SHARED DYNAMIC Bump) RETURNS "
            "IMMUTABLE VALUE Iterator OF integer:\n"
            "\tDEFER print(alias.get())\n"
            "\tYIELD 1\n"
            "END FUNCTION watch\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n");
        append_outer_var(source, sizeof source, "a", 1);
        append_text(
            source, sizeof source,
            "\tMUTABLE VALUE VARIABLE b: SHARED DYNAMIC "
            "Bump = NEW Outer(n: 0, inner: NEW Bad(n: 0) "
            "AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "\tMUTABLE VALUE VARIABLE alias: SHARED "
            "DYNAMIC Bump = b\n"
            "\tMUTABLE VALUE VARIABLE gen: Iterator OF "
            "integer = watch(alias)\n"
            "\tFOR IMMUTABLE VALUE x: integer IN gen:\n"
            "\t\tprint(x)\n"
            "\t\tBREAK\n"
            "\tEND\n"
            "\tprint(run(a, 10))\n"
            "\tprint(run(b, 30000))\n"
            "END FUNCTION main\n");
        expect_error_matches_vm(source,
                                "1\n220\n1999900199990\n",
                                "division by zero");
    }

    /* A defer inside the outer body reads the nested
       state of each inner type where the VM reads it. */
    {
        static char source[32768];
        source[0] = '\0';
        append_trait(source, sizeof source);
        append_type(source, sizeof source, 1);
        append_type(source, sizeof source, 10);
        append_text(
            source, sizeof source,
            "PRIVATE STRUCTURE Outer:\n"
            "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
            "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
            "DYNAMIC Bump\n"
            "END STRUCTURE Outer\n"
            "IMPLEMENT Bump FOR Outer:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            "Outer) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tDEFER print(\"outer {SELF.n} "
            "{SELF.inner.get()}\")\n"
            "\t\tBIND SELF.n + SELF.inner.bump() TO "
            "SELF.n\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION bump\n"
            "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
            "Outer) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN SELF.n * 1000 + SELF.inner.get()\n"
            "\tEND FUNCTION get\n"
            "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: "
            "Outer, MUTABLE VALUE next: SHARED DYNAMIC "
            "Bump) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND next TO SELF.inner\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION swap\n"
            "END IMPLEMENT Outer\n");
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n");
        append_outer_var(source, sizeof source, "a", 1);
        append_outer_var(source, sizeof source, "b", 10);
        append_text(source, sizeof source,
                    "\tprint(run(a, 3))\n"
                    "\tprint(a.get())\n"
                    "\tprint(run(b, 3))\n"
                    "\tprint(b.get())\n"
                    "END FUNCTION main\n");
        expect_matches_vm(source,
                          "outer 1 1\n"
                          "outer 3 2\n"
                          "outer 6 3\n"
                          "10\n"
                          "6003\n"
                          "outer 10 10\n"
                          "outer 30 20\n"
                          "outer 60 30\n"
                          "100\n"
                          "60030\n");
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
