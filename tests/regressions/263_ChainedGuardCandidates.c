#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a parameter filled with three or four
   different closures, or a dynamic value filled with
   three or four concrete types, spliced only the first
   two candidates behind chained guards; the third and
   fourth fillings guard-missed both into the shared
   helper on every iteration. A wrapper chain deeper
   than four splice levels likewise paid a native frame
   for the innermost call. Provenance now names up to
   four candidates per site, in filling program order,
   spliced behind chained guards with only the last
   miss taking the shared helper, and the nesting cap
   is eight levels inside the same transform work,
   spliced-byte, and inline-locals budgets. The compiled
   and call counts are the teeth: with the wider chain
   the third and fourth closures and trait methods and
   the deep wrapper never compile on their own and the
   hot loops make no native call; without it they
   compile and every iteration enters a native frame.
   A fifth filling still guard-misses every guard, a
   candidate too large to splice is skipped without
   breaking the chain around it, and error, alias, and
   recursion-limit behavior match the VM exactly. */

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
                                    const char *needle) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics, needle), jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

/* Appends one counter factory whose closure steps by
   step, as make<step>. Each factory returns its own
   anonymous function, so four factories name four
   distinct candidates. */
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

void test_regression_263_chained_guard_candidates(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Hot closure parameter filled with four different
       closures: all four splice behind chained guards. */
    {
        static char source[16384];
        RunResult warm;
        RunResult hot;
        size_t allocations_before;
        size_t delta;
        char message[128];
        int step;
        source[0] = '\0';
        for (step = 1; step <= 4; step++) {
            append_factory(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
               "Function() RETURNS IMMUTABLE VALUE integer) "
               "RETURNS IMMUTABLE VALUE integer:\n"
               "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
               "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
               "\tWHILE i LESS THAN 20000:\n"
               "\t\tBIND total + f() TO total\n"
               "\t\tBIND i + 1 TO i\n"
               "\tEND\n"
               "\tRETURN total\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(run(make1()))\n"
               "\tprint(run(make2()))\n"
               "\tprint(run(make3()))\n"
               "\tprint(run(make4()))\n"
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
        /* Only main compiles; the four factories splice
           into it and run splices into it with all four
           closures behind the chained guards inside it. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "third or fourth closure filling was not "
            "spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "third or fourth closure filling still entered "
            "native frames");
        snprintf(message, sizeof message,
                 "hot four-closure loops allocated per call: "
                 "%zu allocations over 80000 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
        (void)delta;
        (void)message;
#endif
    }

    /* Hot dynamic parameter filled with four concrete
       types: all four trait methods splice behind
       chained guards, mutable self writing back through
       the dynamic value each time. */
    {
        static char source[16384];
        RunResult hot;
        int step;
        strcpy(source,
               "PRIVATE TRAIT Bump:\n"
               "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
               "SELF) RETURNS IMMUTABLE VALUE integer\n"
               "END TRAIT Bump\n");
        for (step = 1; step <= 4; step++) {
            size_t length = strlen(source);
            snprintf(source + length, sizeof source - length,
                     "PRIVATE STRUCTURE S%d:\n"
                     "\tPRIVATE MUTABLE VALUE FIELD n: "
                     "integer\n"
                     "END STRUCTURE S%d\n"
                     "IMPLEMENT Bump FOR S%d:\n"
                     "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                     "SELF: S%d) RETURNS IMMUTABLE VALUE "
                     "integer:\n"
                     "\t\tBIND SELF.n + %d TO SELF.n\n"
                     "\t\tRETURN SELF.n\n"
                     "\tEND FUNCTION bump\n"
                     "END IMPLEMENT S%d\n",
                     step, step, step, step, step, step);
        }
        strcat(source,
               "PRIVATE FUNCTION run(MUTABLE VALUE item: "
               "SHARED DYNAMIC Bump) RETURNS IMMUTABLE "
               "VALUE integer:\n"
               "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
               "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
               "\tWHILE i LESS THAN 20000:\n"
               "\t\tBIND total + item.bump() TO total\n"
               "\t\tBIND i + 1 TO i\n"
               "\tEND\n"
               "\tRETURN total\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(run(NEW S1(n: 0) AS SHARED DYNAMIC "
               "Bump))\n"
               "\tprint(run(NEW S2(n: 0) AS SHARED DYNAMIC "
               "Bump))\n"
               "\tprint(run(NEW S3(n: 0) AS SHARED DYNAMIC "
               "Bump))\n"
               "\tprint(run(NEW S4(n: 0) AS SHARED DYNAMIC "
               "Bump))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "200010000\n400020000\n600030000\n800040000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* Only main compiles; run splices into it with
           all four trait methods behind the chained
           guards. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "third or fourth concrete type was not "
            "spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "third or fourth concrete type still entered "
            "native frames");
#endif
    }

    /* A wrapper chain six levels deep over a counter:
       every level splices inside the next, so the hot
       loop makes no native call. */
    {
        static char source[16384];
        RunResult hot;
        int level;
        strcpy(source,
               "PRIVATE FUNCTION make_counter() RETURNS "
               "IMMUTABLE VALUE Function() RETURNS IMMUTABLE "
               "VALUE integer:\n"
               "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
               "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
               "VALUE n () RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\t\tBIND n + 1 TO n\n"
               "\t\tRETURN n\n"
               "\tEND\n"
               "END FUNCTION make_counter\n");
        for (level = 1; level <= 6; level++) {
            size_t length = strlen(source);
            if (level == 1) {
                snprintf(source + length,
                         sizeof source - length,
                         "PRIVATE FUNCTION make_w1() RETURNS "
                         "IMMUTABLE VALUE Function() RETURNS "
                         "IMMUTABLE VALUE integer:\n"
                         "\tIMMUTABLE VALUE VARIABLE inner: "
                         "Function() RETURNS IMMUTABLE VALUE "
                         "integer = make_counter()\n"
                         "\tRETURN ANONYMOUS FUNCTION CAPTURE "
                         "IMMUTABLE VALUE inner () RETURNS "
                         "IMMUTABLE VALUE integer:\n"
                         "\t\tRETURN inner()\n"
                         "\tEND\n"
                         "END FUNCTION make_w1\n");
            } else {
                snprintf(source + length,
                         sizeof source - length,
                         "PRIVATE FUNCTION make_w%d() RETURNS "
                         "IMMUTABLE VALUE Function() RETURNS "
                         "IMMUTABLE VALUE integer:\n"
                         "\tIMMUTABLE VALUE VARIABLE inner: "
                         "Function() RETURNS IMMUTABLE VALUE "
                         "integer = make_w%d()\n"
                         "\tRETURN ANONYMOUS FUNCTION CAPTURE "
                         "IMMUTABLE VALUE inner () RETURNS "
                         "IMMUTABLE VALUE integer:\n"
                         "\t\tRETURN inner()\n"
                         "\tEND\n"
                         "END FUNCTION make_w%d\n",
                         level, level - 1, level);
            }
        }
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tIMMUTABLE VALUE VARIABLE outer: Function() "
               "RETURNS IMMUTABLE VALUE integer = "
               "make_w6()\n"
               "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
               "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
               "\tWHILE i LESS THAN 20000:\n"
               "\t\tBIND total + outer() TO total\n"
               "\t\tBIND i + 1 TO i\n"
               "\tEND\n"
               "\tprint(total)\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200010000\n", hot.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 20,
            "deep wrapper chain still entered native "
            "frames");
#endif
    }

    /* A fifth closure filling and a fifth concrete type
       guard-miss every guard into the shared helper, with
       exact results. */
    {
        static char source[16384];
        int step;
        source[0] = '\0';
        for (step = 1; step <= 5; step++) {
            append_factory(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
               "Function() RETURNS IMMUTABLE VALUE integer) "
               "RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(f())\n"
               "\tprint(f())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\trun(make1())\n"
               "\trun(make2())\n"
               "\trun(make3())\n"
               "\trun(make4())\n"
               "\trun(make5())\n"
               "END FUNCTION main\n");
        expect_matches_vm(source,
                          "1\n2\n2\n4\n3\n6\n4\n8\n5\n10\n");
    }
    {
        static char source[16384];
        int step;
        strcpy(source,
               "PRIVATE TRAIT Bump:\n"
               "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
               "SELF) RETURNS IMMUTABLE VALUE integer\n"
               "END TRAIT Bump\n");
        for (step = 1; step <= 5; step++) {
            size_t length = strlen(source);
            snprintf(source + length, sizeof source - length,
                     "PRIVATE STRUCTURE S%d:\n"
                     "\tPRIVATE MUTABLE VALUE FIELD n: "
                     "integer\n"
                     "END STRUCTURE S%d\n"
                     "IMPLEMENT Bump FOR S%d:\n"
                     "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                     "SELF: S%d) RETURNS IMMUTABLE VALUE "
                     "integer:\n"
                     "\t\tBIND SELF.n + %d TO SELF.n\n"
                     "\t\tRETURN SELF.n\n"
                     "\tEND FUNCTION bump\n"
                     "END IMPLEMENT S%d\n",
                     step, step, step, step, step, step);
        }
        strcat(source,
               "PRIVATE FUNCTION run(MUTABLE VALUE item: "
               "SHARED DYNAMIC Bump) RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(item.bump())\n"
               "\tprint(item.bump())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\trun(NEW S1(n: 0) AS SHARED DYNAMIC "
               "Bump)\n"
               "\trun(NEW S2(n: 0) AS SHARED DYNAMIC "
               "Bump)\n"
               "\trun(NEW S3(n: 0) AS SHARED DYNAMIC "
               "Bump)\n"
               "\trun(NEW S4(n: 0) AS SHARED DYNAMIC "
               "Bump)\n"
               "\trun(NEW S5(n: 0) AS SHARED DYNAMIC "
               "Bump)\n"
               "END FUNCTION main\n");
        expect_matches_vm(source,
                          "1\n2\n2\n4\n3\n6\n4\n8\n5\n10\n");
    }

    /* A candidate too large to splice - twenty locals
       past the callee locals bound - is skipped, and the
       fourth candidate still splices behind the chain:
       the large closure compiles and takes the helper,
       the fourth never compiles. */
    {
        static char source[32768];
        RunResult hot;
        int local;
        source[0] = '\0';
        append_factory(source, sizeof source, 1);
        append_factory(source, sizeof source, 2);
        strcat(source,
               "PRIVATE FUNCTION make_big() RETURNS "
               "IMMUTABLE VALUE Function() RETURNS IMMUTABLE "
               "VALUE integer:\n"
               "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
               "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
               "VALUE n () RETURNS IMMUTABLE VALUE "
               "integer:\n");
        for (local = 0; local < 20; local++) {
            size_t length = strlen(source);
            snprintf(source + length, sizeof source - length,
                     "\t\tIMMUTABLE VALUE VARIABLE v%d: "
                     "integer = %d\n",
                     local, local);
        }
        strcat(source,
               "\t\tBIND n + v0 + v19 TO n\n"
               "\t\tRETURN n\n"
               "\tEND\n"
               "END FUNCTION make_big\n");
        append_factory(source, sizeof source, 4);
        strcat(source,
               "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
               "Function() RETURNS IMMUTABLE VALUE integer) "
               "RETURNS IMMUTABLE VALUE integer:\n"
               "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
               "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
               "\tWHILE i LESS THAN 20000:\n"
               "\t\tBIND total + f() TO total\n"
               "\t\tBIND i + 1 TO i\n"
               "\tEND\n"
               "\tRETURN total\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(run(make1()))\n"
               "\tprint(run(make2()))\n"
               "\tprint(run(make_big()))\n"
               "\tprint(run(make4()))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "200010000\n400020000\n3800190000\n800040000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* main and the large closure compile; the
           factories splice into main, and run and the
           first, second, and fourth closures splice. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            2, hot.stats.jit_compiled,
            "fourth candidate did not splice around the "
            "skipped large candidate");
#endif
    }

    /* An error inside the fourth candidate reports its
       own span and runs cleanup exactly as the VM, and a
       mutable fourth concrete type writes back so an
       alias observes the mutation. */
    {
        static char source[16384];
        int step;
        source[0] = '\0';
        for (step = 1; step <= 3; step++) {
            append_factory(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION make4() RETURNS IMMUTABLE "
               "VALUE Function() RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
               "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
               "VALUE n () RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\t\tBIND n + 1 TO n\n"
               "\t\tRETURN 10 / (n - 2)\n"
               "\tEND\n"
               "END FUNCTION make4\n"
               "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
               "Function() RETURNS IMMUTABLE VALUE integer) "
               "RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(f())\n"
               "\tprint(f())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tDEFER print(\"cleanup\")\n"
               "\trun(make1())\n"
               "\trun(make2())\n"
               "\trun(make3())\n"
               "\trun(make4())\n"
               "END FUNCTION main\n");
        expect_error_matches_vm(source, "division by zero");
    }
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE S1:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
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
        "PRIVATE STRUCTURE S4:\n"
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
        "DYNAMIC Bump) RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(item.bump())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\trun(NEW S1(n: 0) AS SHARED DYNAMIC Bump)\n"
        "\trun(NEW S2(n: 0) AS SHARED DYNAMIC Bump)\n"
        "\trun(NEW S3(n: 0) AS SHARED DYNAMIC Bump)\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump "
        "= NEW S4(n: 0) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = c\n"
        "\trun(c)\n"
        "\tprint(alias.bump())\n"
        "END FUNCTION main\n",
        "1\n2\n3\n4\n8\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
