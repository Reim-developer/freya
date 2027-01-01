#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the borrowed dynamic self snapshot bound
   stopped at four heap fields, so a mutable-self trait
   method over a structure with five or more string or
   array-like fields retained a copy of the concrete self
   on entry and wrote it back on exit - a field array
   allocation, its release, and the old concrete release
   on every call - where the same body over four heap
   fields snapshot-retained each field into an inline
   local and allocated nothing. The bound now matches
   the callee locals and captures bounds: sixteen heap
   fields borrow, extending the inline area by at most
   sixteen snapshot slots, and a structure past the
   bound keeps the retained copy with exact results.
   The allocation count is the teeth: the hot loops
   allocate per call without the wider borrow and do
   not with it. Replaced heap fields keep their old
   values in the snapshots until the exit releases them
   in reverse field order, an error before the first
   mutation restores the concrete value with all sixteen
   heap fields intact, and an error after a heap
   mutation still bars the borrow and discards the
   mutation exactly as the retained copy does. The
   mixed candidates also splice nested inside the
   caller, where the spanless finalizer drain at a
   splice entry must not leave the inner function's
   helper attribution behind for a caller helper. */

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
   allocation delta stays under the bound: the teeth that
   the borrow engaged instead of allocating a concrete
   copy per call. */
static void expect_hot_borrow(const char *label,
                              const char *source,
                              const char *expected,
                              size_t bound) {
    RunResult warm = run_source_options(source, 1, 1);
    size_t allocations_before;
    RunResult hot;
    size_t delta;
    char message[128];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                  warm.diagnostics);
    allocations_before = freya_runtime_total_allocations();
    hot = run_source_options(source, 1, 1);
    delta = freya_runtime_total_allocations() -
            allocations_before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, hot.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(
        hot.stats.jit_compiled >= 1,
        "borrowed candidate was not spliced");
    snprintf(message, sizeof message,
             "%s: borrowed candidate still entered native "
             "frames: %zu calls",
             label, hot.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(hot.stats.jit_calls < 10,
                             message);
    snprintf(message, sizeof message,
             "%s: hot borrowed loop allocated per call: "
             "%zu allocations",
             label, delta);
    TEST_ASSERT_TRUE_MESSAGE(delta < bound, message);
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
    (void)label;
    (void)delta;
    (void)message;
    (void)bound;
#endif
}

static void expect_error_matches_vm(const char *source,
                                    const char *expected,
                                    const char *needle,
                                    int borrow_expected) {
    size_t allocations_before =
        freya_runtime_total_allocations();
    RunResult jit = run_source_options(source, 1, 1);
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

static void append_text(char *source, size_t capacity,
                        const char *text) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length, "%s", text);
}

/* Appends count string fields s1..s<count>. */
static void append_string_fields(char *source,
                                 size_t capacity, int count) {
    int field;
    for (field = 1; field <= count; field++) {
        size_t length = strlen(source);
        snprintf(source + length, capacity - length,
                 "\tPRIVATE MUTABLE VALUE FIELD s%d: "
                 "string\n",
                 field);
    }
}

/* Appends constructor arguments for s1..s<count>, each
   holding its own index as text. */
static void append_string_args(char *source, size_t capacity,
                               int count) {
    int field;
    for (field = 1; field <= count; field++) {
        size_t length = strlen(source);
        snprintf(source + length, capacity - length,
                 ", s%d: \"x%d\"", field, field);
    }
}

/* Appends the Bump trait with a stepping bump, a counter
   read, and a label read of the last string field. */
static void append_bump_trait(char *source, size_t capacity) {
    append_text(source, capacity,
                "PRIVATE TRAIT Bump:\n"
                "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
                "SELF, IMMUTABLE VALUE step: integer) "
                "RETURNS IMMUTABLE VALUE integer\n"
                "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
                "SELF) RETURNS IMMUTABLE VALUE integer\n"
                "\tPUBLIC FUNCTION label(IMMUTABLE VALUE "
                "SELF: SELF) RETURNS IMMUTABLE VALUE "
                "string\n"
                "END TRAIT Bump\n");
}

/* Appends a structure name with a counter and count
   string fields, implementing Bump by stepping with the
   argument past the snapshot slots. */
static void append_wide_type(char *source, size_t capacity,
                             const char *name, int count) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "PRIVATE STRUCTURE %s:\n"
             "\tPRIVATE MUTABLE VALUE FIELD n: integer\n",
             name);
    append_string_fields(source, capacity, count);
    length = strlen(source);
    snprintf(source + length, capacity - length,
             "END STRUCTURE %s\n"
             "IMPLEMENT Bump FOR %s:\n"
             "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
             "%s, IMMUTABLE VALUE step: integer) RETURNS "
             "IMMUTABLE VALUE integer:\n"
             "\t\tBIND SELF.n + step TO SELF.n\n"
             "\t\tRETURN SELF.n\n"
             "\tEND FUNCTION bump\n"
             "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
             "%s) RETURNS IMMUTABLE VALUE integer:\n"
             "\t\tRETURN SELF.n\n"
             "\tEND FUNCTION get\n"
             "\tPUBLIC FUNCTION label(IMMUTABLE VALUE "
             "SELF: %s) RETURNS IMMUTABLE VALUE string:\n"
             "\t\tRETURN SELF.s%d\n"
             "\tEND FUNCTION label\n"
             "END IMPLEMENT %s\n",
             name, name, name, name, name, count, name);
}

static void append_run(char *source, size_t capacity) {
    append_text(source, capacity,
                "PRIVATE FUNCTION run(MUTABLE VALUE item: "
                "SHARED DYNAMIC Bump, IMMUTABLE VALUE "
                "count: integer) RETURNS IMMUTABLE VALUE "
                "integer:\n"
                "\tMUTABLE VALUE VARIABLE total: integer = "
                "0\n"
                "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
                "\tWHILE i LESS THAN count:\n"
                "\t\tBIND total + item.bump(1) TO total\n"
                "\t\tBIND i + 1 TO i\n"
                "\tEND\n"
                "\tRETURN total\n"
                "END FUNCTION run\n");
}

void test_regression_276_heap_snapshot_bound(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Sixteen heap fields at the bound: the snapshots
       retain and release in place, the step argument
       binds past all sixteen snapshot slots, and an
       alias observes the mutation and the last field.
       No field array allocates per call. */
    {
        static char source[32768];
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        append_wide_type(source, sizeof source, "S1", 16);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tMUTABLE VALUE VARIABLE c: SHARED "
                    "DYNAMIC Bump = NEW S1(n: 0");
        append_string_args(source, sizeof source, 16);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump\n"
                    "\tMUTABLE VALUE VARIABLE alias: SHARED "
                    "DYNAMIC Bump = c\n"
                    "\tprint(run(c, 20000))\n"
                    "\tprint(alias.get())\n"
                    "\tprint(alias.label())\n"
                    "END FUNCTION main\n");
        expect_hot_borrow("wide16", source,
                          "200010000\n20000\nx16\n", 2000);
    }

    /* Candidates with sixteen, two, and zero heap fields
       share one inline area behind chained guards: a
       guard miss leaves the snapshot slots void, each
       entry binds its own snapshots and shifted locals,
       and no candidate allocates per call. */
    {
        static char source[32768];
        source[0] = '\0';
        append_text(source, sizeof source,
                    "PRIVATE TRAIT Bump:\n"
                    "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                    "SELF: SELF) RETURNS IMMUTABLE VALUE "
                    "integer\n"
                    "END TRAIT Bump\n");
        append_text(source, sizeof source,
                    "PRIVATE STRUCTURE Wide:\n"
                    "\tPRIVATE MUTABLE VALUE FIELD n: "
                    "integer\n");
        append_string_fields(source, sizeof source, 16);
        append_text(source, sizeof source,
                    "END STRUCTURE Wide\n"
                    "IMPLEMENT Bump FOR Wide:\n"
                    "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                    "SELF: Wide) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\t\tBIND SELF.n + 1 TO SELF.n\n"
                    "\t\tRETURN SELF.n\n"
                    "\tEND FUNCTION bump\n"
                    "END IMPLEMENT Wide\n"
                    "PRIVATE STRUCTURE Narrow:\n"
                    "\tPRIVATE MUTABLE VALUE FIELD n: "
                    "integer\n"
                    "\tPRIVATE MUTABLE VALUE FIELD s: "
                    "string\n"
                    "\tPRIVATE MUTABLE VALUE FIELD items: "
                    "ARRAY OF integer\n"
                    "END STRUCTURE Narrow\n"
                    "IMPLEMENT Bump FOR Narrow:\n"
                    "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                    "SELF: Narrow) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\t\tBIND SELF.n + 2 TO SELF.n\n"
                    "\t\tRETURN SELF.n\n"
                    "\tEND FUNCTION bump\n"
                    "END IMPLEMENT Narrow\n"
                    "PRIVATE STRUCTURE Plain:\n"
                    "\tPRIVATE MUTABLE VALUE FIELD n: "
                    "integer\n"
                    "END STRUCTURE Plain\n"
                    "IMPLEMENT Bump FOR Plain:\n"
                    "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                    "SELF: Plain) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\t\tBIND SELF.n + 3 TO SELF.n\n"
                    "\t\tRETURN SELF.n\n"
                    "\tEND FUNCTION bump\n"
                    "END IMPLEMENT Plain\n"
                    "PRIVATE FUNCTION run(MUTABLE VALUE "
                    "item: SHARED DYNAMIC Bump, IMMUTABLE "
                    "VALUE count: integer) RETURNS "
                    "IMMUTABLE VALUE integer:\n"
                    "\tMUTABLE VALUE VARIABLE total: "
                    "integer = 0\n"
                    "\tMUTABLE VALUE VARIABLE i: integer = "
                    "0\n"
                    "\tWHILE i LESS THAN count:\n"
                    "\t\tBIND total + item.bump() TO "
                    "total\n"
                    "\t\tBIND i + 1 TO i\n"
                    "\tEND\n"
                    "\tRETURN total\n"
                    "END FUNCTION run\n"
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tprint(run(NEW Wide(n: 0");
        append_string_args(source, sizeof source, 16);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump, 20000))\n"
                    "\tprint(run(NEW Narrow(n: 0, s: \"x\", "
                    "items: ARRAY 9 END) AS SHARED DYNAMIC "
                    "Bump, 20000))\n"
                    "\tprint(run(NEW Plain(n: 0) AS SHARED "
                    "DYNAMIC Bump, 20000))\n"
                    "\tprint(run(NEW Wide(n: 0");
        append_string_args(source, sizeof source, 16);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump, 20000))\n"
                    "END FUNCTION main\n");
        expect_hot_borrow("mixed", source,
                          "200010000\n400020000\n"
                          "600030000\n200010000\n",
                          2000);
    }

    /* Two generator fields among sixteen heap fields,
       replaced through arguments bound past the snapshot
       slots: the snapshots hold the old iterators until
       the exit, whose reverse field order finalizes the
       second field before the first, exactly as the
       writeback release lands them on the shared path. */
    {
        static char source[32768];
        source[0] = '\0';
        append_text(source, sizeof source,
                    "PRIVATE TRAIT Bump:\n"
                    "\tPUBLIC FUNCTION replace(MUTABLE "
                    "VALUE SELF: SELF, IMMUTABLE VALUE "
                    "next1: Iterator OF integer, IMMUTABLE "
                    "VALUE next2: Iterator OF integer) "
                    "RETURNS IMMUTABLE VALUE integer\n"
                    "END TRAIT Bump\n"
                    "PRIVATE STRUCTURE S1:\n"
                    "\tPRIVATE MUTABLE VALUE FIELD n: "
                    "integer\n");
        append_string_fields(source, sizeof source, 14);
        append_text(source, sizeof source,
                    "\tPRIVATE MUTABLE VALUE FIELD g1: "
                    "Iterator OF integer\n"
                    "\tPRIVATE MUTABLE VALUE FIELD g2: "
                    "Iterator OF integer\n"
                    "END STRUCTURE S1\n"
                    "IMPLEMENT Bump FOR S1:\n"
                    "\tPUBLIC FUNCTION replace(MUTABLE "
                    "VALUE SELF: S1, IMMUTABLE VALUE "
                    "next1: Iterator OF integer, IMMUTABLE "
                    "VALUE next2: Iterator OF integer) "
                    "RETURNS IMMUTABLE VALUE integer:\n"
                    "\t\tBIND SELF.n + 1 TO SELF.n\n"
                    "\t\tBIND next1 TO SELF.g1\n"
                    "\t\tBIND next2 TO SELF.g2\n"
                    "\t\tRETURN SELF.n\n"
                    "\tEND FUNCTION replace\n"
                    "END IMPLEMENT S1\n"
                    "PRIVATE GENERATOR FUNCTION watch("
                    "IMMUTABLE VALUE tag: integer) RETURNS "
                    "IMMUTABLE VALUE Iterator OF integer:\n"
                    "\tDEFER print(\"drop {tag}\")\n"
                    "\tYIELD tag\n"
                    "END FUNCTION watch\n"
                    "PRIVATE FUNCTION run(MUTABLE VALUE "
                    "item: SHARED DYNAMIC Bump, IMMUTABLE "
                    "VALUE next1: Iterator OF integer, "
                    "IMMUTABLE VALUE next2: Iterator OF "
                    "integer, IMMUTABLE VALUE count: "
                    "integer) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\tMUTABLE VALUE VARIABLE total: "
                    "integer = 0\n"
                    "\tMUTABLE VALUE VARIABLE i: integer = "
                    "0\n"
                    "\tWHILE i LESS THAN count:\n"
                    "\t\tBIND total + item.replace(next1, "
                    "next2) TO total\n"
                    "\t\tBIND i + 1 TO i\n"
                    "\tEND\n"
                    "\tRETURN total\n"
                    "END FUNCTION run\n"
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tMUTABLE VALUE VARIABLE first1: "
                    "Iterator OF integer = watch(1)\n"
                    "\tFOR IMMUTABLE VALUE x: integer IN "
                    "first1:\n"
                    "\t\tprint(x)\n"
                    "\t\tBREAK\n"
                    "\tEND\n"
                    "\tMUTABLE VALUE VARIABLE first2: "
                    "Iterator OF integer = watch(2)\n"
                    "\tFOR IMMUTABLE VALUE y: integer IN "
                    "first2:\n"
                    "\t\tprint(y)\n"
                    "\t\tBREAK\n"
                    "\tEND\n"
                    "\tMUTABLE VALUE VARIABLE c: SHARED "
                    "DYNAMIC Bump = NEW S1(n: 0");
        append_string_args(source, sizeof source, 14);
        append_text(source, sizeof source,
                    ", g1: first1, g2: first2) AS SHARED "
                    "DYNAMIC Bump\n"
                    "\tBIND watch(9) TO first1\n"
                    "\tBIND watch(10) TO first2\n"
                    "\tprint(run(c, first1, first2, "
                    "20000))\n"
                    "END FUNCTION main\n");
        expect_hot_borrow("replace", source,
                          "1\n2\ndrop 2\ndrop 1\n"
                          "200010000\n",
                          2000);
    }

    /* An error before the first mutation over sixteen
       heap fields restores the borrowed concrete value
       with its heap fields intact: the generator
       finalizer reads the alias label and counter at
       their last written-back state. */
    {
        static char source[32768];
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE STRUCTURE S1:\n"
                    "\tPRIVATE MUTABLE VALUE FIELD n: "
                    "integer\n");
        append_string_fields(source, sizeof source, 16);
        append_text(source, sizeof source,
                    "END STRUCTURE S1\n"
                    "IMPLEMENT Bump FOR S1:\n"
                    "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                    "SELF: S1, IMMUTABLE VALUE step: "
                    "integer) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\t\tBIND SELF.n + step + 0 / (20000 - "
                    "SELF.n) TO SELF.n\n"
                    "\t\tRETURN SELF.n\n"
                    "\tEND FUNCTION bump\n"
                    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE "
                    "SELF: S1) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\t\tRETURN SELF.n\n"
                    "\tEND FUNCTION get\n"
                    "\tPUBLIC FUNCTION label(IMMUTABLE "
                    "VALUE SELF: S1) RETURNS IMMUTABLE "
                    "VALUE string:\n"
                    "\t\tRETURN SELF.s16\n"
                    "\tEND FUNCTION label\n"
                    "END IMPLEMENT S1\n");
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE GENERATOR FUNCTION watch("
                    "MUTABLE VALUE alias: SHARED DYNAMIC "
                    "Bump) RETURNS IMMUTABLE VALUE "
                    "Iterator OF integer:\n"
                    "\tDEFER print(\"{alias.label()} "
                    "{alias.get()}\")\n"
                    "\tYIELD 1\n"
                    "END FUNCTION watch\n"
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tMUTABLE VALUE VARIABLE item: SHARED "
                    "DYNAMIC Bump = NEW S1(n: 0");
        append_string_args(source, sizeof source, 16);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump\n"
                    "\tMUTABLE VALUE VARIABLE alias: SHARED "
                    "DYNAMIC Bump = item\n"
                    "\tMUTABLE VALUE VARIABLE gen: Iterator "
                    "OF integer = watch(alias)\n"
                    "\tFOR IMMUTABLE VALUE x: integer IN "
                    "gen:\n"
                    "\t\tprint(x)\n"
                    "\t\tBREAK\n"
                    "\tEND\n"
                    "\tprint(run(item, 30000))\n"
                    "END FUNCTION main\n");
        expect_error_matches_vm(source, "1\nx16 20000\n",
                                "division by zero", 1);
    }

    /* A failing instruction after a heap mutation over
       sixteen heap fields bars the borrow, so the
       replaced label and the counter are discarded on
       the error exactly as the retained copy discards
       them. */
    {
        static char source[32768];
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE STRUCTURE S1:\n"
                    "\tPRIVATE MUTABLE VALUE FIELD n: "
                    "integer\n");
        append_string_fields(source, sizeof source, 16);
        append_text(source, sizeof source,
                    "END STRUCTURE S1\n"
                    "IMPLEMENT Bump FOR S1:\n"
                    "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                    "SELF: S1, IMMUTABLE VALUE step: "
                    "integer) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\t\tIF SELF.n EQUAL 19999:\n"
                    "\t\t\tBIND \"z\" TO SELF.s16\n"
                    "\t\tEND\n"
                    "\t\tBIND SELF.n + step TO SELF.n\n"
                    "\t\tRETURN 10 / (20000 - SELF.n)\n"
                    "\tEND FUNCTION bump\n"
                    "\tPUBLIC FUNCTION get(IMMUTABLE VALUE "
                    "SELF: S1) RETURNS IMMUTABLE VALUE "
                    "integer:\n"
                    "\t\tRETURN SELF.n\n"
                    "\tEND FUNCTION get\n"
                    "\tPUBLIC FUNCTION label(IMMUTABLE "
                    "VALUE SELF: S1) RETURNS IMMUTABLE "
                    "VALUE string:\n"
                    "\t\tRETURN SELF.s16\n"
                    "\tEND FUNCTION label\n"
                    "END IMPLEMENT S1\n");
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE GENERATOR FUNCTION watch("
                    "MUTABLE VALUE alias: SHARED DYNAMIC "
                    "Bump) RETURNS IMMUTABLE VALUE "
                    "Iterator OF integer:\n"
                    "\tDEFER print(\"{alias.label()} "
                    "{alias.get()}\")\n"
                    "\tYIELD 1\n"
                    "END FUNCTION watch\n"
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tMUTABLE VALUE VARIABLE item: SHARED "
                    "DYNAMIC Bump = NEW S1(n: 0");
        append_string_args(source, sizeof source, 16);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump\n"
                    "\tMUTABLE VALUE VARIABLE alias: SHARED "
                    "DYNAMIC Bump = item\n"
                    "\tMUTABLE VALUE VARIABLE gen: Iterator "
                    "OF integer = watch(alias)\n"
                    "\tFOR IMMUTABLE VALUE x: integer IN "
                    "gen:\n"
                    "\t\tprint(x)\n"
                    "\t\tBREAK\n"
                    "\tEND\n"
                    "\tprint(run(item, 30000))\n"
                    "END FUNCTION main\n");
        expect_error_matches_vm(source, "1\nx16 19999\n",
                                "division by zero", 0);
    }

    /* An error in the caller after a nested borrowed
       splice reports the caller span: the finalizer
       drain at the splice entry reads no span, so it must
       not leave the inner function's attribution behind
       for the caller's division helper, which would pair
       the inner chunk with a caller offset past its end. */
    {
        static char source[32768];
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        append_wide_type(source, sizeof source, "S1", 16);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tMUTABLE VALUE VARIABLE c: SHARED "
                    "DYNAMIC Bump = NEW S1(n: 0");
        append_string_args(source, sizeof source, 16);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump\n"
                    "\tprint(run(c, 20000))\n"
                    "\tMUTABLE VALUE VARIABLE z: integer = "
                    "0\n"
                    "\tprint(10 / z)\n"
                    "END FUNCTION main\n");
        expect_error_matches_vm(source, "200010000\n",
                                "division by zero", 0);
    }

    /* A deferred cleanup in the caller frame bars the
       borrow in its splice chain, so the retained copy
       runs and the deferred read sees the final label
       after the writeback, exactly as the VM leaves it. */
    {
        static char source[32768];
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        append_wide_type(source, sizeof source, "S1", 16);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tMUTABLE VALUE VARIABLE c: SHARED "
                    "DYNAMIC Bump = NEW S1(n: 0");
        append_string_args(source, sizeof source, 16);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump\n"
                    "\tMUTABLE VALUE VARIABLE alias: SHARED "
                    "DYNAMIC Bump = c\n"
                    "\tDEFER print(alias.label())\n"
                    "\tprint(run(c, 20000))\n"
                    "\tprint(alias.get())\n"
                    "END FUNCTION main\n");
        expect_matches_vm(source,
                          "200010000\n20000\nx16\n");
    }

    /* Seventeen heap fields, one past the bound, keep
       the retained copy with exact results. */
    {
        static char source[32768];
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        append_wide_type(source, sizeof source, "S1", 17);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n"
                    "\tMUTABLE VALUE VARIABLE c: SHARED "
                    "DYNAMIC Bump = NEW S1(n: 0");
        append_string_args(source, sizeof source, 17);
        append_text(source, sizeof source,
                    ") AS SHARED DYNAMIC Bump\n"
                    "\tprint(run(c, 20000))\n"
                    "\tprint(c.get())\n"
                    "\tprint(c.label())\n"
                    "END FUNCTION main\n");
        expect_matches_vm(source,
                          "200010000\n20000\nx17\n");
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
