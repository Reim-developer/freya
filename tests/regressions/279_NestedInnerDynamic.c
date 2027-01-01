#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a trait method delegating to a dynamic
   field - an outer counter whose bump calls the inner
   dynamic value it holds - spliced the outer body into
   its caller but paid the shared dynamic helper for the
   inner call on every iteration, because provenance
   never named the inner candidate: the outer method's
   self slot had no filling sites, since a dynamic call
   fills self from the dynamic value, not from an
   argument a call site passes. The concrete value a
   MAKE_DYNAMIC build carries now fills the self slot
   of every trait method its vtable names, so a load or
   store path rooted at self reads the concrete place
   the filling built and the dynamic field inside it
   names its candidate, and the inner call splices
   inside the outer splice. The native call count is
   the teeth: the hot loops enter a native frame per
   inner call without the self filling and do not with
   it. The guard stays the authority: an inner value
   replaced with a different concrete type, and a
   second outer value whose inner field holds a
   different type than the first filling named, guard-
   miss into the shared helper with exact results, and
   error and defer behavior inside the nested splice
   match the VM exactly. */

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

/* Runs the source hot under the JIT and asserts the
   inner call spliced: no native frame entry per call. */
static void expect_hot_nested(const char *label,
                              const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    char message[128];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(
        jit.stats.jit_compiled >= 1,
        "nested candidate was not spliced");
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

/* The Bump trait with a counter read, an Inner counter,
   an Outer counter delegating to its inner dynamic
   field, and the hot run loop. */
static void append_nested(char *source, size_t capacity) {
    append_text(
        source, capacity,
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Inner\n"
        "IMPLEMENT Bump FOR Inner:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Inner\n"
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
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 1000 + SELF.inner.get()\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Outer\n"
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

void test_regression_279_nested_inner_dynamic(void) {
    size_t baseline = freya_runtime_live_objects();

    /* The inner load path: the outer splice carries the
       inner splice, an alias observes both counters, and
       the immutable get delegates through the same field. */
    {
        static char source[32768];
        source[0] = '\0';
        append_nested(source, sizeof source);
        append_text(
            source, sizeof source,
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
            "Bump = NEW Outer(n: 0, inner: NEW Inner(n: 0) "
            "AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
            "Bump = item\n"
            "\tprint(run(item, 20000))\n"
            "\tprint(alias.get())\n"
            "END FUNCTION main\n");
        expect_hot_nested("nested", source,
                          "1333533340000\n"
                          "200010020000\n");
    }

    /* The filling build inside a factory names the same
       inner candidate as a build in main. */
    {
        static char source[32768];
        source[0] = '\0';
        append_nested(source, sizeof source);
        append_text(
            source, sizeof source,
            "PRIVATE FUNCTION make() RETURNS IMMUTABLE "
            "VALUE SHARED DYNAMIC Bump:\n"
            "\tRETURN NEW Outer(n: 0, inner: NEW Inner(n: "
            "0) AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "END FUNCTION make\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
            "Bump = make()\n"
            "\tprint(run(item, 20000))\n"
            "\tprint(item.get())\n"
            "END FUNCTION main\n");
        expect_hot_nested("factory", source,
                          "1333533340000\n"
                          "200010020000\n");
    }

    /* Three delegation levels splice level by level. */
    expect_hot_nested(
        "deep",
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Leaf:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Leaf\n"
        "IMPLEMENT Bump FOR Leaf:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Leaf) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Leaf\n"
        "PRIVATE STRUCTURE Mid:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Mid\n"
        "IMPLEMENT Bump FOR Mid:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Mid) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Mid\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Bump FOR Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Outer\n"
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
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(run(NEW Outer(n: 0, inner: NEW Mid(n: 0, "
        "inner: NEW Leaf(n: 0) AS SHARED DYNAMIC Bump) AS "
        "SHARED DYNAMIC Bump) AS SHARED DYNAMIC Bump, "
        "20000))\n"
        "END FUNCTION main\n",
        "20000\n");

    /* The inner store path: storing the field back into
       itself, then loading it for the call, keeps the
       candidate the filling named. */
    expect_hot_nested(
        "store",
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Inner\n"
        "IMPLEMENT Bump FOR Inner:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Bump FOR Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.inner TO SELF.inner\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Outer\n"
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
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(run(NEW Outer(n: 0, inner: NEW Inner(n: "
        "0) AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
        "Bump, 20000))\n"
        "END FUNCTION main\n",
        "1333533340000\n");

    /* Storing a fresh inner value before the call names
       the stored candidate, with exact results: each
       call replaces the inner counter, so it reads one
       after every bump. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Inner\n"
        "IMPLEMENT Bump FOR Inner:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Bump FOR Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND NEW Inner(n: 0) AS SHARED DYNAMIC Bump "
        "TO SELF.inner\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 1000 + SELF.inner.get()\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Outer\n"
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
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
        "Bump = NEW Outer(n: 0, inner: NEW Inner(n: 0) AS "
        "SHARED DYNAMIC Bump) AS SHARED DYNAMIC Bump\n"
        "\tprint(run(item, 20000))\n"
        "\tprint(item.get())\n"
        "END FUNCTION main\n",
        "200010000\n20000001\n");

    /* A second outer value whose inner field holds a
       different concrete type than the first filling
       named, and an inner value replaced through a swap
       with each type in turn, guard-miss or hit with
       exact results. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: SELF, "
        "MUTABLE VALUE next: SHARED DYNAMIC Bump) RETURNS "
        "IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Inner\n"
        "IMPLEMENT Bump FOR Inner:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: Inner, "
        "MUTABLE VALUE next: SHARED DYNAMIC Bump) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION swap\n"
        "END IMPLEMENT Inner\n"
        "PRIVATE STRUCTURE Other:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Other\n"
        "IMPLEMENT Bump FOR Other:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Other) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 10 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Other) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: Other, "
        "MUTABLE VALUE next: SHARED DYNAMIC Bump) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION swap\n"
        "END IMPLEMENT Other\n"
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
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 1000 + SELF.inner.get()\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: Outer, "
        "MUTABLE VALUE next: SHARED DYNAMIC Bump) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tBIND next TO SELF.inner\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION swap\n"
        "END IMPLEMENT Outer\n"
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
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED DYNAMIC Bump = "
        "NEW Outer(n: 0, inner: NEW Inner(n: 0) AS SHARED "
        "DYNAMIC Bump) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE b: SHARED DYNAMIC Bump = "
        "NEW Outer(n: 0, inner: NEW Other(n: 0) AS SHARED "
        "DYNAMIC Bump) AS SHARED DYNAMIC Bump\n"
        "\tprint(run(a, 20000))\n"
        "\tprint(a.get())\n"
        "\tprint(run(b, 20000))\n"
        "\tprint(b.get())\n"
        "\tprint(a.swap(NEW Other(n: 100) AS SHARED "
        "DYNAMIC Bump))\n"
        "\tprint(run(a, 3))\n"
        "\tprint(a.get())\n"
        "\tprint(a.swap(NEW Inner(n: 7) AS SHARED DYNAMIC "
        "Bump))\n"
        "\tprint(run(a, 3))\n"
        "\tprint(a.get())\n"
        "END FUNCTION main\n",
        "1333533340000\n"
        "200010020000\n"
        "13335333400000\n"
        "2000100200000\n"
        "200010000\n"
        "600030700\n"
        "200010360130\n"
        "200010360\n"
        "600031132\n"
        "200010387010\n");

    /* An error inside the inner call, after the outer
       and inner mutations, leaves the alias reading the
       state the VM leaves, finalizer included. */
    expect_error_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Inner\n"
        "IMPLEMENT Bump FOR Inner:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN 10 / (20000 - SELF.n)\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Bump FOR Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 100000 + SELF.inner.get()\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Outer\n"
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
        "END FUNCTION run\n"
        "PRIVATE GENERATOR FUNCTION watch(MUTABLE VALUE "
        "alias: SHARED DYNAMIC Bump) RETURNS IMMUTABLE "
        "VALUE Iterator OF integer:\n"
        "\tDEFER print(alias.get())\n"
        "\tYIELD 1\n"
        "END FUNCTION watch\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
        "Bump = NEW Outer(n: 0, inner: NEW Inner(n: 0) AS "
        "SHARED DYNAMIC Bump) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = item\n"
        "\tMUTABLE VALUE VARIABLE gen: Iterator OF integer "
        "= watch(alias)\n"
        "\tFOR IMMUTABLE VALUE x: integer IN gen:\n"
        "\t\tprint(x)\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tprint(run(item, 30000))\n"
        "END FUNCTION main\n",
        "1\n2002619999\n", "division by zero");

    /* A defer inside the outer body and a defer in the
       caller both read the nested state where the VM
       reads it. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Inner\n"
        "IMPLEMENT Bump FOR Inner:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Inner) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: SHARED "
        "DYNAMIC Bump\n"
        "END STRUCTURE Outer\n"
        "IMPLEMENT Bump FOR Outer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tDEFER print(\"outer {SELF.n} "
        "{SELF.inner.get()}\")\n"
        "\t\tBIND SELF.n + SELF.inner.bump() TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Outer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 1000 + SELF.inner.get()\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Outer\n"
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
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
        "Bump = NEW Outer(n: 0, inner: NEW Inner(n: 0) AS "
        "SHARED DYNAMIC Bump) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = item\n"
        "\tDEFER print(\"main {alias.get()}\")\n"
        "\tprint(run(item, 3))\n"
        "\tprint(alias.get())\n"
        "END FUNCTION main\n",
        "outer 1 1\n"
        "outer 3 2\n"
        "outer 6 3\n"
        "10\n"
        "6003\n"
        "main 6003\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
