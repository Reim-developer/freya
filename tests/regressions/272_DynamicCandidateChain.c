#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a parameter filled with five to eight
   different closures, or a dynamic value filled with five
   to eight concrete types, spliced only the first four
   candidates behind chained guards; the fifth to eighth
   fillings guard-missed every guard into the shared
   helper on every iteration, several times the cost of a
   spliced filling. Provenance now names up to eight
   candidates per site, in filling program order, spliced
   behind chained guards with only the last miss taking
   the shared helper, inside the same total spliced-byte
   budget per caller. That budget is shared fairly among
   the guarded sites of one caller - a chain takes its
   share of the remaining budget divided by the guarded
   sites from it on, unused share rolling forward, with
   a reserve for the spliceable sites after it - so one
   wide chain of large bodies cannot starve a later site
   of every splice. The compiled and call counts are the
   teeth: with the wider chain the fifth to eighth
   closures and trait methods never compile on their own
   and the hot loops make no native call; without it they
   compile and every iteration enters a native frame. A
   ninth filling still guard-misses every guard, a
   candidate too large to splice is skipped without
   breaking the chain around it, and error, defer, alias,
   and error-after-mutation behavior in the eighth
   candidate match the VM exactly. */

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

/* Appends one counter factory whose closure steps by
   step, as make<step>. Each factory returns its own
   anonymous function, so eight factories name eight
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

/* Appends one structure S<step> implementing Bump by
   stepping its counter by step. */
static void append_bump_type(char *source, size_t capacity,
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
             "END IMPLEMENT S%d\n",
             step, step, step, step, step, step);
}

static void append_bump_trait(char *source, size_t capacity) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "PRIVATE TRAIT Bump:\n"
             "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
             "SELF) RETURNS IMMUTABLE VALUE integer\n"
             "END TRAIT Bump\n");
}

void test_regression_272_dynamic_candidate_chain(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Hot dynamic parameter filled with eight concrete
       types: all eight trait methods splice behind
       chained guards, mutable self writing back through
       the dynamic value each time. */
    {
        static char source[32768];
        RunResult hot;
        int step;
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        for (step = 1; step <= 8; step++) {
            append_bump_type(source, sizeof source, step);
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
               "VALUE void:\n");
        for (step = 1; step <= 8; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(NEW S%d(n: 0) AS SHARED "
                     "DYNAMIC Bump))\n",
                     step);
        }
        strcat(source, "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "200010000\n400020000\n600030000\n800040000\n"
            "1000050000\n1200060000\n1400070000\n"
            "1600080000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* Main and run compile: run splices into main
           with all eight trait methods behind the chained
           guards until the caller budget fills, and the
           remaining run calls enter the compiled run,
           whose own splice carries the same chain. No
           trait method compiles on its own. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            2, hot.stats.jit_compiled,
            "fifth to eighth concrete type was not "
            "spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "fifth to eighth concrete type still entered "
            "native frames");
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
#endif
    }

    /* Hot closure parameter filled with eight different
       closures: all eight splice behind chained guards. */
    {
        static char source[32768];
        RunResult hot;
        int step;
        source[0] = '\0';
        for (step = 1; step <= 8; step++) {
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
               "VALUE void:\n");
        for (step = 1; step <= 8; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(make%d()))\n", step);
        }
        strcat(source, "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "200010000\n400020000\n600030000\n800040000\n"
            "1000050000\n1200060000\n1400070000\n"
            "1600080000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* Main and run compile: the eight factories
           splice into main, run splices into main with
           all eight closures behind the chained guards
           until the caller budget fills, and the
           remaining run calls enter the compiled run,
           whose own splice carries the same chain. No
           factory or closure compiles on its own. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            2, hot.stats.jit_compiled,
            "fifth to eighth closure filling was not "
            "spliced");
        /* The run calls past the caller budget are the
           only native entries. */
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 20,
            "fifth to eighth closure filling still "
            "entered native frames");
#endif
    }

    /* Two guarded sites in one caller, each filled with
       eight concrete types whose bodies are just under
       the callee byte bound: the first chain takes its
       fair share of the spliced-byte budget, five
       bodies, instead of all eight, so the second site
       still splices its fifth candidate and the hot
       loop over the first filling of one site and the
       fifth of the other makes no native call. Without
       the fair share the first chain spends the budget
       and the fifth candidate of the second site takes
       the shared helper on every iteration. */
    {
        static char source[65536];
        RunResult hot;
        int step;
        int pad;
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        for (step = 1; step <= 16; step++) {
            char prefix = step <= 8 ? 'A' : 'B';
            int index = step <= 8 ? step : step - 8;
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "PRIVATE STRUCTURE %c%d:\n"
                     "\tPRIVATE MUTABLE VALUE FIELD n: "
                     "integer\n"
                     "END STRUCTURE %c%d\n"
                     "IMPLEMENT Bump FOR %c%d:\n"
                     "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
                     "SELF: %c%d) RETURNS IMMUTABLE VALUE "
                     "integer:\n",
                     prefix, index, prefix, index, prefix,
                     index, prefix, index);
            for (pad = 0; pad < 9; pad++) {
                strcat(source,
                       "\t\tBIND SELF.n + 1 TO SELF.n\n");
            }
            length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\t\tRETURN SELF.n\n"
                     "\tEND FUNCTION bump\n"
                     "END IMPLEMENT %c%d\n",
                     prefix, index);
        }
        strcat(source,
               "PRIVATE FUNCTION run(MUTABLE VALUE first: "
               "SHARED DYNAMIC Bump, MUTABLE VALUE second: "
               "SHARED DYNAMIC Bump, IMMUTABLE VALUE count: "
               "integer) RETURNS IMMUTABLE VALUE integer:\n"
               "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
               "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
               "\tWHILE i LESS THAN count:\n"
               "\t\tBIND total + first.bump() TO total\n"
               "\t\tBIND total + second.bump() TO total\n"
               "\t\tBIND i + 1 TO i\n"
               "\tEND\n"
               "\tRETURN total\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 8; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(NEW A%d(n: 0) AS SHARED "
                     "DYNAMIC Bump, NEW B%d(n: 0) AS SHARED "
                     "DYNAMIC Bump, 1))\n",
                     step, step);
        }
        strcat(source,
               "\tprint(run(NEW A1(n: 0) AS SHARED DYNAMIC "
               "Bump, NEW B5(n: 0) AS SHARED DYNAMIC Bump, "
               "20000))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "18\n18\n18\n18\n18\n18\n18\n18\n"
            "3600180000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* Main and run compile, and the sixth to eighth
           candidate of each site compile for their cold
           helper calls; the first five of each site
           splice, so the hot fifth candidate of the
           second site never compiles or enters a native
           frame. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            8, hot.stats.jit_compiled,
            "fair budget share did not splice the fifth "
            "candidate of the second guarded site");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 30,
            "fifth candidate of the second guarded site "
            "still entered native frames");
#endif
    }

    /* A ninth closure filling and a ninth concrete type
       guard-miss every guard into the shared helper, with
       exact results. */
    {
        static char source[32768];
        int step;
        source[0] = '\0';
        for (step = 1; step <= 9; step++) {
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
               "VALUE void:\n");
        for (step = 1; step <= 9; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\trun(make%d())\n", step);
        }
        strcat(source, "END FUNCTION main\n");
        expect_matches_vm(
            source,
            "1\n2\n2\n4\n3\n6\n4\n8\n5\n10\n6\n12\n7\n14\n"
            "8\n16\n9\n18\n");
    }
    {
        static char source[32768];
        int step;
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        for (step = 1; step <= 9; step++) {
            append_bump_type(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION run(MUTABLE VALUE item: "
               "SHARED DYNAMIC Bump) RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(item.bump())\n"
               "\tprint(item.bump())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 9; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\trun(NEW S%d(n: 0) AS SHARED DYNAMIC "
                     "Bump)\n",
                     step);
        }
        strcat(source, "END FUNCTION main\n");
        expect_matches_vm(
            source,
            "1\n2\n2\n4\n3\n6\n4\n8\n5\n10\n6\n12\n7\n14\n"
            "8\n16\n9\n18\n");
    }

    /* A candidate too large to splice - twenty locals
       past the callee locals bound - at the fifth
       position is skipped, and the sixth to eighth
       candidates still splice behind the chain: the
       large closure compiles and takes the helper, the
       sixth to eighth never compile. */
    {
        static char source[32768];
        RunResult hot;
        int step;
        int local;
        source[0] = '\0';
        for (step = 1; step <= 4; step++) {
            append_factory(source, sizeof source, step);
        }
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
            snprintf(source + length,
                     sizeof source - length,
                     "\t\tIMMUTABLE VALUE VARIABLE v%d: "
                     "integer = %d\n",
                     local, local);
        }
        strcat(source,
               "\t\tBIND n + v0 + v19 TO n\n"
               "\t\tRETURN n\n"
               "\tEND\n"
               "END FUNCTION make_big\n");
        for (step = 6; step <= 8; step++) {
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
               "\tprint(run(make_big()))\n"
               "\tprint(run(make6()))\n"
               "\tprint(run(make7()))\n"
               "\tprint(run(make8()))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "200010000\n400020000\n600030000\n800040000\n"
            "3800190000\n1200060000\n1400070000\n"
            "1600080000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* Main, run, and the large closure compile; the
           eight factories splice into main and the other
           seven closures splice and never compile on
           their own. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            3, hot.stats.jit_compiled,
            "sixth to eighth candidate did not splice "
            "around the skipped large candidate");
#endif
    }

    /* An error inside the eighth closure candidate
       reports its own span and runs the deferred cleanup
       exactly as the VM. */
    {
        static char source[32768];
        int step;
        source[0] = '\0';
        for (step = 1; step <= 7; step++) {
            append_factory(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION make8() RETURNS IMMUTABLE "
               "VALUE Function() RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
               "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE "
               "VALUE n () RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\t\tBIND n + 1 TO n\n"
               "\t\tRETURN 10 / (n - 2)\n"
               "\tEND\n"
               "END FUNCTION make8\n"
               "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
               "Function() RETURNS IMMUTABLE VALUE integer) "
               "RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(f())\n"
               "\tprint(f())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tDEFER print(\"cleanup\")\n");
        for (step = 1; step <= 8; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\trun(make%d())\n", step);
        }
        strcat(source, "END FUNCTION main\n");
        expect_error_matches_vm(
            source,
            "1\n2\n2\n4\n3\n6\n4\n8\n5\n10\n6\n12\n7\n14\n"
            "-10\ncleanup\n",
            "division by zero");
    }

    /* A mutable eighth concrete type writes back so an
       alias observes the mutation, and an error after a
       heap mutation in the eighth candidate discards the
       mutation exactly as the retained copy does, the
       deferred alias read seeing the last written-back
       state. */
    {
        static char source[32768];
        int step;
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        for (step = 1; step <= 8; step++) {
            append_bump_type(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION run(MUTABLE VALUE item: "
               "SHARED DYNAMIC Bump) RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(item.bump())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 7; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\trun(NEW S%d(n: 0) AS SHARED DYNAMIC "
                     "Bump)\n",
                     step);
        }
        strcat(source,
               "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC "
               "Bump = NEW S8(n: 0) AS SHARED DYNAMIC "
               "Bump\n"
               "\tMUTABLE VALUE VARIABLE alias: SHARED "
               "DYNAMIC Bump = c\n"
               "\trun(c)\n"
               "\tprint(alias.bump())\n"
               "END FUNCTION main\n");
        expect_matches_vm(source,
                          "1\n2\n3\n4\n5\n6\n7\n8\n16\n");
    }
    {
        static char source[32768];
        int step;
        strcpy(source,
               "PRIVATE TRAIT Bump:\n"
               "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
               "SELF) RETURNS IMMUTABLE VALUE integer\n"
               "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
               "SELF) RETURNS IMMUTABLE VALUE integer\n"
               "\tPUBLIC FUNCTION label(IMMUTABLE VALUE "
               "SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
               "END TRAIT Bump\n");
        for (step = 1; step <= 7; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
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
                     "\tPUBLIC FUNCTION get(IMMUTABLE VALUE "
                     "SELF: S%d) RETURNS IMMUTABLE VALUE "
                     "integer:\n"
                     "\t\tRETURN SELF.n\n"
                     "\tEND FUNCTION get\n"
                     "\tPUBLIC FUNCTION label(IMMUTABLE VALUE "
                     "SELF: S%d) RETURNS IMMUTABLE VALUE "
                     "string:\n"
                     "\t\tRETURN \"x\"\n"
                     "\tEND FUNCTION label\n"
                     "END IMPLEMENT S%d\n",
                     step, step, step, step, step, step, step,
                     step);
        }
        strcat(source,
               "PRIVATE STRUCTURE S8:\n"
               "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
               "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
               "END STRUCTURE S8\n"
               "IMPLEMENT Bump FOR S8:\n"
               "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
               "S8) RETURNS IMMUTABLE VALUE integer:\n"
               "\t\tBIND \"z\" TO SELF.s\n"
               "\t\tBIND SELF.n + 1 TO SELF.n\n"
               "\t\tRETURN 10 / (2 - SELF.n)\n"
               "\tEND FUNCTION bump\n"
               "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: "
               "S8) RETURNS IMMUTABLE VALUE integer:\n"
               "\t\tRETURN SELF.n\n"
               "\tEND FUNCTION get\n"
               "\tPUBLIC FUNCTION label(IMMUTABLE VALUE "
               "SELF: S8) RETURNS IMMUTABLE VALUE string:\n"
               "\t\tRETURN SELF.s\n"
               "\tEND FUNCTION label\n"
               "END IMPLEMENT S8\n"
               "PRIVATE FUNCTION run(MUTABLE VALUE item: "
               "SHARED DYNAMIC Bump) RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(item.bump())\n"
               "\tprint(item.bump())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 7; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\trun(NEW S%d(n: 0) AS SHARED DYNAMIC "
                     "Bump)\n",
                     step);
        }
        strcat(source,
               "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC "
               "Bump = NEW S8(n: 0, s: \"x\") AS SHARED "
               "DYNAMIC Bump\n"
               "\tMUTABLE VALUE VARIABLE alias: SHARED "
               "DYNAMIC Bump = c\n"
               "\tDEFER print(\"{alias.label()} "
               "{alias.get()}\")\n"
               "\trun(c)\n"
               "END FUNCTION main\n");
        /* The first eighth-candidate call writes back
           label z and counter 1; the second replaces the
           label and counter, then errors, and both
           mutations are discarded. */
        expect_error_matches_vm(
            source,
            "1\n2\n2\n4\n3\n6\n4\n8\n5\n10\n6\n12\n7\n14\n"
            "10\nz 1\n",
            "division by zero");
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
