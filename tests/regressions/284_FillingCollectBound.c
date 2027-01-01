#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: one slot search collected only the first
   32 distinct fillings, so a filling behind 32 distinct
   earlier fillings was never collected or counted,
   however many sites filled the slot with it: the hot
   value guard-missed every guard into the shared helper
   on every iteration, and its frequency could not take
   a guard from a filling seen once. A slot search now
   collects up to 256 distinct fillings, coalescing
   repeated fillings through a hash index over the same
   structural comparison that decides two fillings are
   one, so frequency decides the eight guards until
   that bound and a filling past it is still not
   collected. The guards remain the authority: an
   evicted filling and an inner value swapped for a
   type no filling named guard-miss into the shared
   path with exact results, swapping back hits again,
   and error, defer, and alias writeback behavior in a
   frequent filling past the old bound matches the VM
   exactly. The native call count is the teeth: the hot
   loops enter a native frame per call without the
   wider collect and do not with it, and the hot loop
   past the new bound still does. */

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
                             "frequent filling was not "
                             "spliced");
    /* The cold evicted fillings enter a native frame
       per cold call; the hot loop enters none. Without
       the wider collect the hot loop alone enters one
       per iteration, past twenty thousand. */
    snprintf(message, sizeof message,
             "%s: hot call still entered native frames: "
             "%zu calls",
             label, jit.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 2000,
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

static void append_value(char *source, size_t capacity,
                         long long value) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length, "%lld\n",
             value);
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

/* Appends one cold outer filling holding an S<step>
   inner, run for ten steps: the outer returns the
   triangular multiples of step, summing to 220 * step. */
static void append_outer_call(char *source, size_t capacity,
                              int step) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "\tprint(run(NEW Outer(n: 0, inner: NEW S%d(n: "
             "0) AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
             "Bump, 10))\n",
             step);
}

/* Appends the 32 distinct cold outer fillings and the
   twenty frequent fillings of one inner type named by
   the caller, with their expected output. */
static void append_cold_and_frequent(char *source,
                                     size_t capacity,
                                     char *expected,
                                     size_t expected_capacity,
                                     const char *frequent_call,
                                     long long frequent_value) {
    int i;
    for (i = 1; i <= 32; i++) {
        append_outer_call(source, capacity, i);
        append_value(expected, expected_capacity, 220LL * i);
    }
    for (i = 0; i < 20; i++) {
        append_text(source, capacity, frequent_call);
        append_value(expected, expected_capacity,
                     frequent_value);
    }
}

/* One counter factory whose closure steps by step, as
   make<step>. */
static void append_factory(char *source, size_t capacity,
                           int step) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "PRIVATE FUNCTION make%d() RETURNS IMMUTABLE "
             "VALUE Function() RETURNS IMMUTABLE VALUE "
             "integer:\n"
             "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
             "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
             "VALUE n () RETURNS IMMUTABLE VALUE integer:\n"
             "\t\tBIND n + %d TO n\n"
             "\t\tRETURN n\n"
             "\tEND\n"
             "END FUNCTION make%d\n",
             step, step, step);
}

void test_regression_284_filling_collect_bound(void) {
    size_t baseline = freya_runtime_live_objects();

    /* The frequent outer filling behind 32 distinct
       outer fillings: its inner type is the 33rd
       distinct filling of the outer self slot, counted
       twenty-one times, so it takes a guard and both
       the outer and inner calls splice. */
    {
        static char source[65536];
        static char expected[8192];
        source[0] = '\0';
        expected[0] = '\0';
        append_trait(source, sizeof source);
        {
            int i;
            for (i = 1; i <= 33; i++) {
                append_type(source, sizeof source, i);
            }
        }
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n");
        append_cold_and_frequent(
            source, sizeof source, expected, sizeof expected,
            "\tprint(run(NEW Outer(n: 0, inner: NEW S33(n: "
            "0) AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump, 10))\n",
            7260);
        append_text(
            source, sizeof source,
            "\tMUTABLE VALUE VARIABLE hot: SHARED DYNAMIC "
            "Bump = NEW Outer(n: 0, inner: NEW S33(n: 0) "
            "AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "\tprint(run(hot, 20000))\n"
            "\tprint(hot.get())\n"
            "END FUNCTION main\n");
        append_value(expected, sizeof expected,
                     44006600220000LL);
        append_value(expected, sizeof expected,
                     6600330660000LL);
        expect_hot("frequent 33rd outer filling", source,
                   expected);
    }

    /* An evicted filling and an inner value swapped
       for a type no filling named guard-miss with exact
       results, and swapping back to the frequent type
       hits again. */
    {
        static char source[65536];
        static char expected[8192];
        source[0] = '\0';
        expected[0] = '\0';
        append_trait(source, sizeof source);
        {
            int i;
            for (i = 1; i <= 34; i++) {
                append_type(source, sizeof source, i);
            }
        }
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n");
        append_cold_and_frequent(
            source, sizeof source, expected, sizeof expected,
            "\tprint(run(NEW Outer(n: 0, inner: NEW S33(n: "
            "0) AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump, 10))\n",
            7260);
        append_text(
            source, sizeof source,
            "\tMUTABLE VALUE VARIABLE a: SHARED DYNAMIC "
            "Bump = NEW Outer(n: 0, inner: NEW S33(n: 0) "
            "AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "\tprint(run(a, 100))\n"
            "\tprint(a.get())\n"
            "\tprint(a.swap(NEW S34(n: 0) AS SHARED "
            "DYNAMIC Bump))\n"
            "\tprint(run(a, 3))\n"
            "\tprint(a.get())\n"
            "\tprint(a.swap(NEW S33(n: 7) AS SHARED "
            "DYNAMIC Bump))\n"
            "\tprint(run(a, 3))\n"
            "\tprint(a.get())\n");
        append_outer_call(source, sizeof source, 32);
        append_text(source, sizeof source, "END FUNCTION main\n");
        append_value(expected, sizeof expected, 5666100);
        append_value(expected, sizeof expected, 166653300);
        append_value(expected, sizeof expected, 166650);
        append_value(expected, sizeof expected, 500290);
        append_value(expected, sizeof expected, 166854102);
        append_value(expected, sizeof expected, 166854);
        append_value(expected, sizeof expected, 500934);
        append_value(expected, sizeof expected, 167073106);
        append_value(expected, sizeof expected, 7040);
        expect_matches_vm(source, expected);
    }

    /* A frequent map filling behind 32 distinct map
       fillings: the map place, key included, coalesces
       through the hash index, so the value read by key
       names the frequent inner type behind a guard. */
    {
        static char source[65536];
        static char expected[8192];
        int i;
        source[0] = '\0';
        expected[0] = '\0';
        append_trait(source, sizeof source);
        for (i = 1; i <= 33; i++) {
            append_type(source, sizeof source, i);
        }
        append_text(
            source, sizeof source,
            "PRIVATE FUNCTION run_map(MUTABLE VALUE m: Map "
            "OF string TO (SHARED DYNAMIC Bump), IMMUTABLE "
            "VALUE count: integer) RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN count:\n"
            "\t\tMUTABLE VALUE VARIABLE item: SHARED "
            "DYNAMIC Bump = m AT \"k\"\n"
            "\t\tBIND total + item.bump() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run_map\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n");
        for (i = 1; i <= 32; i++) {
            size_t length = strlen(source);
            snprintf(source + length, sizeof source - length,
                     "\tprint(run_map(Map OF string TO "
                     "(SHARED DYNAMIC Bump) { \"k\": NEW "
                     "S%d(n: 0) AS SHARED DYNAMIC Bump }, "
                     "10))\n",
                     i);
            append_value(expected, sizeof expected, 55LL * i);
        }
        for (i = 0; i < 20; i++) {
            append_text(
                source, sizeof source,
                "\tprint(run_map(Map OF string TO (SHARED "
                "DYNAMIC Bump) { \"k\": NEW S33(n: 0) AS "
                "SHARED DYNAMIC Bump }, 10))\n");
            append_value(expected, sizeof expected, 1815);
        }
        append_text(
            source, sizeof source,
            "\tprint(run_map(Map OF string TO (SHARED "
            "DYNAMIC Bump) { \"k\": NEW S33(n: 0) AS "
            "SHARED DYNAMIC Bump }, 20000))\n"
            "END FUNCTION main\n");
        append_value(expected, sizeof expected, 6600330000LL);
        expect_hot("frequent 33rd map filling", source,
                   expected);
    }

    /* An error inside the frequent filling past the old
       bound, after its mutation, leaves the alias
       reading the state the VM leaves - the erroring
       mutation discarded with the writeback - defer
       included. */
    {
        static char source[65536];
        static char expected[8192];
        int i;
        source[0] = '\0';
        expected[0] = '\0';
        append_trait(source, sizeof source);
        for (i = 1; i <= 32; i++) {
            append_type(source, sizeof source, i);
        }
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
        append_cold_and_frequent(
            source, sizeof source, expected, sizeof expected,
            "\tprint(run(NEW Outer(n: 0, inner: NEW Bad(n: "
            "0) AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump, 10))\n",
            2200);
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
            "\tprint(run(b, 30000))\n"
            "END FUNCTION main\n");
        append_text(expected, sizeof expected,
                    "1\n1999900199990\n");
        expect_error_matches_vm(source, expected,
                                "division by zero");
    }

    /* A defer inside the frequent filling past the old
       bound reads the nested state where the VM reads
       it, on every spliced call. */
    {
        static char source[65536];
        static char expected[8192];
        int i;
        source[0] = '\0';
        expected[0] = '\0';
        append_trait(source, sizeof source);
        for (i = 1; i <= 32; i++) {
            append_type(source, sizeof source, i);
        }
        append_text(
            source, sizeof source,
            "PRIVATE STRUCTURE Tick:\n"
            "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
            "END STRUCTURE Tick\n"
            "IMPLEMENT Bump FOR Tick:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            "Tick) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tDEFER print(\"tick {SELF.n}\")\n"
            "\t\tBIND SELF.n + 33 TO SELF.n\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION bump\n"
            "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
            "Tick) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION get\n"
            "\tPUBLIC FUNCTION swap(MUTABLE VALUE SELF: "
            "Tick, MUTABLE VALUE next: SHARED DYNAMIC "
            "Bump) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION swap\n"
            "END IMPLEMENT Tick\n");
        append_outer(source, sizeof source);
        append_run(source, sizeof source);
        append_text(source, sizeof source,
                    "PRIVATE FUNCTION main() RETURNS "
                    "IMMUTABLE VALUE void:\n");
        for (i = 1; i <= 32; i++) {
            append_outer_call(source, sizeof source, i);
            append_value(expected, sizeof expected,
                         220LL * i);
        }
        for (i = 0; i < 20; i++) {
            append_text(
                source, sizeof source,
                "\tprint(run(NEW Outer(n: 0, inner: NEW "
                "Tick(n: 0) AS SHARED DYNAMIC Bump) AS "
                "SHARED DYNAMIC Bump, 1))\n");
            append_text(expected, sizeof expected,
                        "tick 33\n33\n");
        }
        append_text(
            source, sizeof source,
            "\tMUTABLE VALUE VARIABLE a: SHARED DYNAMIC "
            "Bump = NEW Outer(n: 0, inner: NEW Tick(n: 0) "
            "AS SHARED DYNAMIC Bump) AS SHARED DYNAMIC "
            "Bump\n"
            "\tprint(run(a, 3))\n"
            "\tprint(a.get())\n"
            "END FUNCTION main\n");
        append_text(expected, sizeof expected,
                    "tick 33\ntick 66\ntick 99\n330\n198099\n");
        expect_matches_vm(source, expected);
    }

    /* The new bound itself: the frequent 256th distinct
       closure filling is collected and splices, and the
       frequent 257th is not collected and guard-misses
       with exact results. */
    {
        static char source[262144];
        static char expected[16384];
        int variant;
        for (variant = 0; variant < 2; variant++) {
            int distinct = variant == 0 ? 256 : 257;
            int i;
            source[0] = '\0';
            expected[0] = '\0';
            for (i = 1; i <= distinct; i++) {
                append_factory(source, sizeof source, i);
            }
            append_text(
                source, sizeof source,
                "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
                "Function() RETURNS IMMUTABLE VALUE "
                "integer, IMMUTABLE VALUE count: integer) "
                "RETURNS IMMUTABLE VALUE integer:\n"
                "\tMUTABLE VALUE VARIABLE total: integer "
                "= 0\n"
                "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
                "\tWHILE i LESS THAN count:\n"
                "\t\tBIND total + f() TO total\n"
                "\t\tBIND i + 1 TO i\n"
                "\tEND\n"
                "\tRETURN total\n"
                "END FUNCTION run\n"
                "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
                "VALUE void:\n");
            for (i = 1; i < distinct; i++) {
                size_t length = strlen(source);
                snprintf(source + length,
                         sizeof source - length,
                         "\tprint(run(make%d(), 1))\n", i);
                append_value(expected, sizeof expected, i);
            }
            for (i = 0; i < 20; i++) {
                size_t length = strlen(source);
                snprintf(source + length,
                         sizeof source - length,
                         "\tprint(run(make%d(), 1))\n",
                         distinct);
                append_value(expected, sizeof expected,
                             distinct);
            }
            {
                size_t length = strlen(source);
                snprintf(source + length,
                         sizeof source - length,
                         "\tprint(run(make%d(), 20000))\n"
                         "END FUNCTION main\n",
                         distinct);
            }
            append_value(expected, sizeof expected,
                         (long long)distinct * 20000LL *
                             20001LL / 2);
            if (variant == 0) {
                expect_hot("frequent 256th closure filling",
                           source, expected);
            } else {
                RunResult jit =
                    run_source_options(source, 1, 1);
                TEST_ASSERT_EQUAL_INT_MESSAGE(
                    0, jit.status, jit.diagnostics);
                TEST_ASSERT_EQUAL_STRING(expected,
                                         jit.output);
#if FREYA_JIT_SUPPORTED
                TEST_ASSERT_TRUE_MESSAGE(
                    jit.stats.jit_calls > 1000,
                    "frequent 257th closure filling was "
                    "collected past the bound");
#else
                TEST_ASSERT_EQUAL_UINT(
                    0, jit.stats.jit_compiled);
#endif
                expect_matches_vm(source, expected);
            }
        }
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
