#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a mutable-self dynamic splice over a
   structure with a heap field retained a copy of the
   concrete self on entry and wrote it back on exit, so a
   hot trait method over a counter with a name or an
   inventory paid a field array allocation, its release,
   and the old concrete release on every call, several
   times the cost of the same body over scalar fields.
   The leaf borrow now covers heap fields: a string or
   array-like field is snapshot-retained into an inline
   local after self on entry and released in reverse
   field order at the exit, the retain and release pair
   the copy and its writeback performed, and a plain
   nested structure, tuple, or enumeration field whose
   only heap leaves are strings needs no snapshot. The
   allocation count is the teeth: the hot loops allocate
   per call without the borrow and do not with it. A
   replaced heap field keeps its old value in the
   snapshot until the exit, so a generator field
   finalizer lands where the shared path lands it, an
   error before the first mutation restores the concrete
   value with its heap fields intact, and an error after
   a heap mutation still bars the borrow and discards
   the mutation exactly as the retained copy does. */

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
static void expect_hot_borrow(const char *source,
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
    TEST_ASSERT_TRUE_MESSAGE(
        hot.stats.jit_calls < 10,
        "borrowed candidate still entered native frames");
    snprintf(message, sizeof message,
             "hot borrowed loop allocated per call: %zu "
             "allocations",
             delta);
    TEST_ASSERT_TRUE_MESSAGE(delta < bound, message);
#else
    TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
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

void test_regression_269_dynamic_heap_borrow(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Hot dynamic parameter over a structure with a
       string and an array field: the snapshots retain and
       release in place, the shifted argument binds past
       them, and no field array allocates per call. An
       alias observes the mutation and the heap fields. */
    expect_hot_borrow(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF, "
        "IMMUTABLE VALUE step: integer) RETURNS IMMUTABLE "
        "VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE string\n"
        "\tPUBLIC FUNCTION size(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD items: ARRAY OF "
        "integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1, "
        "IMMUTABLE VALUE step: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tBIND SELF.n + step TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF.s\n"
        "\tEND FUNCTION label\n"
        "\tPUBLIC FUNCTION size(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF.items)\n"
        "\tEND FUNCTION size\n"
        "END IMPLEMENT S1\n"
        "PRIVATE FUNCTION run(MUTABLE VALUE item: SHARED "
        "DYNAMIC Bump, IMMUTABLE VALUE count: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN count:\n"
        "\t\tBIND total + item.bump(1) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump = "
        "NEW S1(n: 0, s: \"x\", items: ARRAY 9 END) AS "
        "SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = c\n"
        "\tprint(run(c, 20000))\n"
        "\tprint(alias.get())\n"
        "\tprint(alias.label())\n"
        "\tprint(alias.size())\n"
        "END FUNCTION main\n",
        "200010000\n20000\nx\n1\n", 2000);

    /* Replacing both heap fields per call: the old string
       and array stay alive in the snapshots until the
       exit release, the alias reads the new values, and
       the only per-call allocation is the new array. */
    expect_hot_borrow(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE string\n"
        "\tPUBLIC FUNCTION size(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD items: ARRAY OF "
        "integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tBIND \"y\" TO SELF.s\n"
        "\t\tBIND ARRAY SELF.n, SELF.n END TO "
        "SELF.items\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF.s\n"
        "\tEND FUNCTION label\n"
        "\tPUBLIC FUNCTION size(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF.items)\n"
        "\tEND FUNCTION size\n"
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
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump = "
        "NEW S1(n: 0, s: \"x\", items: ARRAY 9 END) AS "
        "SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = c\n"
        "\tprint(run(c, 20000))\n"
        "\tprint(alias.label())\n"
        "\tprint(alias.size())\n"
        "END FUNCTION main\n",
        "200010000\ny\n2\n", 30000);

    /* Plain nested fields: a nested structure with a
       string leaf, an enumeration with a string payload,
       and a tuple borrow with no snapshot and no deep
       copy per call, mutating through the nested field. */
    expect_hot_borrow(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(integer)\n"
        "\tNamed(string)\n"
        "\tPoint\n"
        "END ENUMERATION Shape\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
        "END STRUCTURE Inner\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: Inner\n"
        "\tPRIVATE MUTABLE VALUE FIELD shape: Shape\n"
        "\tPRIVATE MUTABLE VALUE FIELD pair: (integer, "
        "string)\n"
        "\tPRIVATE MUTABLE VALUE FIELD m: integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tMUTABLE VALUE VARIABLE next_m: integer = "
        "SELF.m + 1\n"
        "\t\tMUTABLE VALUE VARIABLE next_inner: integer = "
        "SELF.inner.n + 1\n"
        "\t\tBIND next_m TO SELF.m\n"
        "\t\tBIND next_inner TO SELF.inner.n\n"
        "\t\tRETURN next_m\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.m + SELF.inner.n\n"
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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump = "
        "NEW S1(inner: NEW Inner(n: 0, s: \"x\"), shape: "
        "Shape::Point, pair: (3, \"z\"), m: 0) AS "
        "SHARED DYNAMIC Bump\n"
        "\tprint(run(c, 20000))\n"
        "\tprint(c.get())\n"
        "END FUNCTION main\n",
        "200010000\n40000\n", 2000);

    /* Four candidates with different snapshot counts
       share one inline area behind chained guards: a
       guard miss leaves the snapshot slots void, each
       entry binds its own snapshots and shifted locals,
       and no candidate allocates per call. */
    expect_hot_borrow(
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
        "PRIVATE STRUCTURE S2:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD a: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD b: ARRAY OF "
        "integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD c: string\n"
        "END STRUCTURE S2\n"
        "IMPLEMENT Bump FOR S2:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S2) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 2 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT S2\n"
        "PRIVATE STRUCTURE S3:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE S3\n"
        "IMPLEMENT Bump FOR S3:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S3) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 3 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT S3\n"
        "PRIVATE STRUCTURE Inner:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
        "END STRUCTURE Inner\n"
        "PRIVATE STRUCTURE S4:\n"
        "\tPRIVATE MUTABLE VALUE FIELD inner: Inner\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE S4\n"
        "IMPLEMENT Bump FOR S4:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S4) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 4 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT S4\n"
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
        "\tprint(run(NEW S2(n: 0, a: \"a\", b: ARRAY 1 "
        "END, c: \"c\") AS SHARED DYNAMIC Bump, 20000))\n"
        "\tprint(run(NEW S3(n: 0) AS SHARED DYNAMIC Bump, "
        "20000))\n"
        "\tprint(run(NEW S4(inner: NEW Inner(n: 0, s: "
        "\"x\"), n: 0) AS SHARED DYNAMIC Bump, 20000))\n"
        "\tprint(run(NEW S2(n: 0, a: \"a\", b: ARRAY 1 "
        "END, c: \"c\") AS SHARED DYNAMIC Bump, 20000))\n"
        "\tprint(run(NEW S1(n: 0, s: \"x\") AS SHARED "
        "DYNAMIC Bump, 20000))\n"
        "END FUNCTION main\n",
        "200010000\n400020000\n600030000\n800040000\n"
        "400020000\n200010000\n",
        2000);

    /* A generator field replaced through a shifted
       argument in a hot loop: the snapshot holds the old
       iterator until the exit, and replacing it with the
       same iterator the caller holds never drops it. */
    expect_hot_borrow(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION replace(MUTABLE VALUE SELF: "
        "SELF, IMMUTABLE VALUE next: Iterator OF integer) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD gen: Iterator OF "
        "integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION replace(MUTABLE VALUE SELF: S1, "
        "IMMUTABLE VALUE next: Iterator OF integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tBIND next TO SELF.gen\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION replace\n"
        "END IMPLEMENT S1\n"
        "PRIVATE GENERATOR FUNCTION watch(IMMUTABLE VALUE "
        "tag: integer) RETURNS IMMUTABLE VALUE Iterator OF "
        "integer:\n"
        "\tDEFER print(\"drop {tag}\")\n"
        "\tYIELD tag\n"
        "END FUNCTION watch\n"
        "PRIVATE FUNCTION run(MUTABLE VALUE item: SHARED "
        "DYNAMIC Bump, IMMUTABLE VALUE next: Iterator OF "
        "integer, IMMUTABLE VALUE count: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN count:\n"
        "\t\tBIND total + item.replace(next) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE first: Iterator OF "
        "integer = watch(1)\n"
        "\tFOR IMMUTABLE VALUE x: integer IN first:\n"
        "\t\tprint(x)\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump = "
        "NEW S1(n: 0, gen: first) AS SHARED DYNAMIC Bump\n"
        "\tprint(run(c, first, 20000))\n"
        "END FUNCTION main\n",
        "1\n200010000\ndrop 1\n", 2000);

    /* The replaced generator finalizer lands at the
       splice exit, before the result prints, exactly as
       the writeback release lands it on the shared path;
       the borrow nested one splice deeper rebases the
       snapshot slots with the self slot. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION replace(MUTABLE VALUE SELF: "
        "SELF, IMMUTABLE VALUE next: Iterator OF integer) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD gen: Iterator OF "
        "integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION replace(MUTABLE VALUE SELF: S1, "
        "IMMUTABLE VALUE next: Iterator OF integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND next TO SELF.gen\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION replace\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT S1\n"
        "PRIVATE GENERATOR FUNCTION watch(IMMUTABLE VALUE "
        "tag: integer) RETURNS IMMUTABLE VALUE Iterator OF "
        "integer:\n"
        "\tDEFER print(\"drop {tag}\")\n"
        "\tYIELD tag\n"
        "END FUNCTION watch\n"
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
        "PRIVATE FUNCTION swap(MUTABLE VALUE item: SHARED "
        "DYNAMIC Bump, IMMUTABLE VALUE next: Iterator OF "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN item.replace(next)\n"
        "END FUNCTION swap\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE first: Iterator OF "
        "integer = watch(1)\n"
        "\tFOR IMMUTABLE VALUE x: integer IN first:\n"
        "\t\tprint(x)\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump = "
        "NEW S1(n: 0, gen: first) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = c\n"
        "\tBIND watch(9) TO first\n"
        "\tprint(run(c, 20000))\n"
        "\tprint(swap(c, watch(2)))\n"
        "\tprint(alias.get())\n"
        "END FUNCTION main\n",
        "1\n200010000\ndrop 1\n20000\n20000\n");

    /* An error before the first mutation restores the
       borrowed concrete value with its heap field intact:
       the generator finalizer reads the alias label and
       counter at their last written-back state. */
    expect_error_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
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
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF.s\n"
        "\tEND FUNCTION label\n"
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
        "\tDEFER print(\"{alias.label()} {alias.get()}\")\n"
        "\tYIELD 1\n"
        "END FUNCTION watch\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
        "Bump = NEW S1(n: 0, s: \"x\") AS SHARED DYNAMIC "
        "Bump\n"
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
        "1\nx 20000\n", "division by zero", 1);

    /* A failing instruction after a heap mutation bars
       the borrow, so the replaced label and the counter
       are discarded on the error exactly as the retained
       copy discards them. */
    expect_error_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: "
        "SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIF SELF.n EQUAL 19999:\n"
        "\t\t\tBIND \"z\" TO SELF.s\n"
        "\t\tEND\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN 10 / (20000 - SELF.n)\n"
        "\tEND FUNCTION bump\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF.s\n"
        "\tEND FUNCTION label\n"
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
        "\tDEFER print(\"{alias.label()} {alias.get()}\")\n"
        "\tYIELD 1\n"
        "END FUNCTION watch\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: SHARED DYNAMIC "
        "Bump = NEW S1(n: 0, s: \"x\") AS SHARED DYNAMIC "
        "Bump\n"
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
        "1\nx 19999\n", "division by zero", 0);

    /* More heap fields than the snapshot bound, and a
       store through a heap field, keep the retained copy
       with exact results. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD a: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD b: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD c: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD d: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD e: string\n"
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
        "\tprint(run(NEW S1(n: 0, a: \"a\", b: \"b\", c: "
        "\"c\", d: \"d\", e: \"e\") AS SHARED DYNAMIC "
        "Bump, 20000))\n"
        "END FUNCTION main\n",
        "200010000\n");
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD items: ARRAY OF "
        "integer\n"
        "END STRUCTURE S1\n"
        "IMPLEMENT Bump FOR S1:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: S1) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tBIND SELF.n TO SELF.items AT 0\n"
        "\t\tRETURN SELF.items AT 0\n"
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
        "\tprint(run(NEW S1(n: 0, items: ARRAY 9 END) AS "
        "SHARED DYNAMIC Bump, 20000))\n"
        "END FUNCTION main\n",
        "200010000\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
