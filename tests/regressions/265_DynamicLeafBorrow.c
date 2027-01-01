#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a mutable-self dynamic splice retained a
   copy of the concrete self on entry and wrote it back
   on exit, so a hot trait method over a scalar-field
   structure paid a field array allocation, its release,
   and the old concrete release on every call, several
   times the cost of the same body behind a closure
   guard. A narrow leaf candidate now borrows the
   concrete value: the entry guard proves the candidate
   structure with scalar fields and no sort guard active,
   moves the concrete value into the inline self slot,
   and the exit moves it back. The allocation count is
   the teeth: the hot four-type loop allocates per call
   without the borrow and does not with it. The proof
   bars a failing instruction after the first self
   mutation, a heap field, and a deferred cleanup in the
   splice chain; those shapes keep the retained copy,
   and error, alias, and defer behavior match the VM
   exactly, including an error before the mutation
   leaving the alias value untouched. */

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

static void expect_error_matches_vm(const char *source,
                                    const char *expected,
                                    const char *needle,
                                    int borrow_expected) {
    /* Default threshold, as shipped: the hot loop tiers
       up inside run and the generator finalizer observes
       the alias after the error unwinds. */
    size_t allocations_before =
        freya_runtime_total_allocations();
    RunResult jit = run_source_options(
        source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
    size_t delta =
        freya_runtime_total_allocations() - allocations_before;
    RunResult vm = run_source_options(source, 0, 1);
#if FREYA_JIT_SUPPORTED
    if (borrow_expected) {
        char message[128];
        snprintf(message, sizeof message,
                 "error case did not borrow: %zu "
                 "allocations over 20000 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 5000, message);
    }
#else
    (void)delta;
    (void)borrow_expected;
#endif
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics, needle), jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

/* Appends one scalar-field structure S<step> whose bump
   steps by step, plus a get reading the field back. */
static void append_counter(char *source, size_t capacity,
                           int step) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "PRIVATE STRUCTURE S%d:\n"
             "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
             "END STRUCTURE S%d\n"
             "IMPLEMENT Bump FOR S%d:\n"
             "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
             "SELF: S%d) RETURNS IMMUTABLE VALUE "
             "integer:\n"
             "\t\tBIND SELF.n + %d TO SELF.n\n"
             "\t\tRETURN SELF.n\n"
             "\tEND FUNCTION bump\n"
             "\tPUBLIC FUNCTION get(IMMUTABLE VALUE "
             "SELF: S%d) RETURNS IMMUTABLE VALUE "
             "integer:\n"
             "\t\tRETURN SELF.n\n"
             "\tEND FUNCTION get\n"
             "END IMPLEMENT S%d\n",
             step, step, step, step, step, step, step);
}

static const char *trait_decl =
    "PRIVATE TRAIT Bump:\n"
    "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
    "RETURNS IMMUTABLE VALUE integer\n"
    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
    "RETURNS IMMUTABLE VALUE integer\n"
    "END TRAIT Bump\n";

static const char *run_decl =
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
    "END FUNCTION run\n";

void test_regression_265_dynamic_leaf_borrow(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Hot dynamic parameter filled with four scalar-field
       types: every candidate borrows, so the loops make
       no native call and allocate nothing per call. */
    {
        static char source[16384];
        RunResult warm;
        RunResult hot;
        size_t allocations_before;
        size_t delta;
        char message[128];
        int step;
        strcpy(source, trait_decl);
        for (step = 1; step <= 4; step++) {
            append_counter(source, sizeof source, step);
        }
        strcat(source, run_decl);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(run(NEW S1(n: 0) AS SHARED DYNAMIC "
               "Bump, 20000))\n"
               "\tprint(run(NEW S2(n: 0) AS SHARED DYNAMIC "
               "Bump, 20000))\n"
               "\tprint(run(NEW S3(n: 0) AS SHARED DYNAMIC "
               "Bump, 20000))\n"
               "\tprint(run(NEW S4(n: 0) AS SHARED DYNAMIC "
               "Bump, 20000))\n"
               "END FUNCTION main\n");
        warm = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                      warm.diagnostics);
        allocations_before = freya_runtime_total_allocations();
        hot = run_source_options(source, 1, 1);
        delta = freya_runtime_total_allocations() -
                allocations_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "200010000\n400020000\n600030000\n800040000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "borrowed candidate was not spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "borrowed candidate still entered native "
            "frames");
        snprintf(message, sizeof message,
                 "hot borrowed loops allocated per call: "
                 "%zu allocations over 80000 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
        (void)delta;
        (void)message;
#endif
    }

    /* The same borrow nested one splice deeper: run
       splices into mid, mid into main, and the borrow
       tag names the rebased self slot. */
    {
        static char source[16384];
        RunResult hot;
        size_t allocations_before;
        size_t delta;
        char message[128];
        strcpy(source, trait_decl);
        append_counter(source, sizeof source, 1);
        strcat(source, run_decl);
        strcat(source,
               "PRIVATE FUNCTION mid(MUTABLE VALUE item: "
               "SHARED DYNAMIC Bump, IMMUTABLE VALUE "
               "count: integer) RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\tRETURN run(item, count)\n"
               "END FUNCTION mid\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(mid(NEW S1(n: 0) AS SHARED DYNAMIC "
               "Bump, 20000))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        allocations_before = freya_runtime_total_allocations();
        hot = run_source_options(source, 1, 1);
        delta = freya_runtime_total_allocations() -
                allocations_before;
        TEST_ASSERT_EQUAL_STRING("200010000\n", hot.output);
#if FREYA_JIT_SUPPORTED
        snprintf(message, sizeof message,
                 "nested borrowed loop allocated per call: "
                 "%zu allocations over 20000 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
#else
        (void)delta;
        (void)message;
#endif
    }

    /* An alias observes every borrowed mutation, and a
       heap-field structure keeps the retained copy with
       exact results. */
    {
        static char source[16384];
        strcpy(source, trait_decl);
        append_counter(source, sizeof source, 3);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC "
               "Bump = NEW S3(n: 0) AS SHARED DYNAMIC "
               "Bump\n"
               "\tMUTABLE VALUE VARIABLE alias: SHARED "
               "DYNAMIC Bump = c\n"
               "\tprint(c.bump())\n"
               "\tprint(alias.get())\n"
               "\tprint(alias.bump())\n"
               "\tprint(c.get())\n"
               "END FUNCTION main\n");
        expect_matches_vm(source, "3\n3\n6\n6\n");
    }
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT S1\n"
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
        "\tprint(run(NEW S1(n: 0, s: \"x\") AS SHARED "
        "DYNAMIC Bump, 20000))\n"
        "END FUNCTION main\n",
        "200010000\n");

    /* An error before the first mutation restores the
       borrowed concrete value: the generator finalizer
       reads the alias at its last written-back state
       after the error unwinds past it. */
    expect_error_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 + 0 / (20000 - SELF.n) TO "
        "SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT S1\n"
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
        "Bump = NEW S1(n: 0) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = item\n"
        "\tMUTABLE VALUE VARIABLE gen: Iterator OF "
        "integer = watch(alias)\n"
        "\tFOR IMMUTABLE VALUE x: integer IN gen:\n"
        "\t\tprint(x)\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tprint(run(item, 30000))\n"
        "END FUNCTION main\n",
        "1\n20000\n", "division by zero", 1);

    /* A failing instruction after the mutation bars the
       borrow, so the mutation is discarded on the error
       exactly as the retained copy discards it. */
    expect_error_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN 10 / (20000 - SELF.n)\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT S1\n"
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
        "Bump = NEW S1(n: 0) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = item\n"
        "\tMUTABLE VALUE VARIABLE gen: Iterator OF "
        "integer = watch(alias)\n"
        "\tFOR IMMUTABLE VALUE x: integer IN gen:\n"
        "\t\tprint(x)\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tprint(run(item, 30000))\n"
        "END FUNCTION main\n",
        "1\n19999\n", "division by zero", 0);

    /* A deferred cleanup in the splice chain bars the
       borrow and still runs with exact state. */
    {
        static char source[16384];
        strcpy(source, trait_decl);
        append_counter(source, sizeof source, 1);
        strcat(source, run_decl);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC "
               "Bump = NEW S1(n: 0) AS SHARED DYNAMIC "
               "Bump\n"
               "\tDEFER print(c.get())\n"
               "\tprint(run(c, 20000))\n"
               "END FUNCTION main\n");
        expect_matches_vm(source, "200010000\n20000\n");
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
