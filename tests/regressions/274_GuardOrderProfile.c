#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: guarded candidates spliced in filling
   program order, so a parameter, capture, or factory
   filled with nine different closures or concrete types
   named only the first eight fillings and the ninth
   guard-missed every guard into the shared helper on
   every iteration, even when the ninth filling filled
   its slot at more sites than the earlier ones, and a
   frequent later filling paid one guard miss per
   earlier candidate - or, past a guarded chain's fair
   budget share, the shared helper - on every iteration.
   Provenance now counts filling frequency at compile
   time: how many filling sites name each candidate,
   with program order breaking ties. The eight guards go
   to the most frequent fillings, most frequent first,
   so a ninth filling seen twice takes the guard of the
   least frequent earlier filling, and a frequent eighth
   filling splices first inside its chain's budget
   share. The guards remain the authority: an evicted
   or unnamed filling guard-misses into the shared
   helper with exact results, and error, defer, alias
   writeback, and error-after-mutation discard in a
   frequent ninth candidate match the VM exactly. The
   compiled and call counts are the teeth: with the
   frequency order the hot ninth filling never compiles
   on its own and the hot loops make no native call;
   without it the ninth filling compiles and every
   iteration enters a native frame. */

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
   step, as make<step>. */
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

static void append_run_dynamic(char *source, size_t capacity) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "PRIVATE FUNCTION run(MUTABLE VALUE item: "
             "SHARED DYNAMIC Bump, IMMUTABLE VALUE count: "
             "integer) RETURNS IMMUTABLE VALUE integer:\n"
             "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
             "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
             "\tWHILE i LESS THAN count:\n"
             "\t\tBIND total + item.bump() TO total\n"
             "\t\tBIND i + 1 TO i\n"
             "\tEND\n"
             "\tRETURN total\n"
             "END FUNCTION run\n");
}

static void append_run_closure(char *source, size_t capacity) {
    size_t length = strlen(source);
    snprintf(source + length, capacity - length,
             "PRIVATE FUNCTION run(IMMUTABLE VALUE f: "
             "Function() RETURNS IMMUTABLE VALUE integer, "
             "IMMUTABLE VALUE count: integer) RETURNS "
             "IMMUTABLE VALUE integer:\n"
             "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
             "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
             "\tWHILE i LESS THAN count:\n"
             "\t\tBIND total + f() TO total\n"
             "\t\tBIND i + 1 TO i\n"
             "\tEND\n"
             "\tRETURN total\n"
             "END FUNCTION run\n");
}

void test_regression_274_guard_order_profile(void) {
    size_t baseline = freya_runtime_live_objects();

    /* Hot dynamic parameter filled with nine concrete
       types, the ninth at two filling sites and the
       others at one: the ninth takes the eighth
       filling's guard and splices first, so the hot
       loop makes no native call. The evicted eighth
       filling guard-misses into the shared helper for
       its one cold call, with exact results. */
    {
        static char source[32768];
        RunResult hot;
        int step;
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        for (step = 1; step <= 9; step++) {
            append_bump_type(source, sizeof source, step);
        }
        append_run_dynamic(source, sizeof source);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 9; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(NEW S%d(n: 0) AS SHARED "
                     "DYNAMIC Bump, 1))\n",
                     step);
        }
        strcat(source,
               "\tprint(run(NEW S9(n: 0) AS SHARED DYNAMIC "
               "Bump, 20000))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "1\n2\n3\n4\n5\n6\n7\n8\n9\n1800090000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* Main and run compile, and the evicted eighth
           trait method compiles for its cold helper
           call; the frequent ninth method splices and
           never compiles on its own. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            3, hot.stats.jit_compiled,
            "frequent ninth concrete type was not "
            "spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 20,
            "frequent ninth concrete type still entered "
            "native frames");
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
#endif
    }

    /* Hot closure parameter filled with nine different
       closures, the ninth factory called at two filling
       sites: the ninth closure takes the eighth
       filling's guard. */
    {
        static char source[32768];
        RunResult hot;
        int step;
        source[0] = '\0';
        for (step = 1; step <= 9; step++) {
            append_factory(source, sizeof source, step);
        }
        append_run_closure(source, sizeof source);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 9; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(make%d(), 1))\n", step);
        }
        strcat(source,
               "\tprint(run(make9(), 20000))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "1\n2\n3\n4\n5\n6\n7\n8\n9\n1800090000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        /* Main and run compile, the nine factories
           splice into main, and the evicted eighth
           closure compiles for its cold helper call; the
           frequent ninth closure splices and never
           compiles on its own. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            3, hot.stats.jit_compiled,
            "frequent ninth closure filling was not "
            "spliced");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 30,
            "frequent ninth closure filling still entered "
            "native frames");
#endif
    }

    /* Two guarded sites in one caller, each filled with
       eight concrete types whose bodies are just under
       the callee byte bound, so each chain's fair budget
       share splices five bodies. The eighth filling of
       the second site fills at two sites, so it orders
       first and splices inside the share; in program
       order it stood past the share and took the shared
       helper on every hot iteration. */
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
               "Bump, NEW B8(n: 0) AS SHARED DYNAMIC Bump, "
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
        /* Main and run compile, and the three candidates
           past each site's budget share compile for
           their cold helper calls; the frequent eighth
           candidate of the second site splices inside
           its share and never compiles or enters a
           native frame. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            8, hot.stats.jit_compiled,
            "frequent eighth candidate did not splice "
            "inside its budget share");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 30,
            "frequent eighth candidate still entered "
            "native frames");
#endif
    }

    /* A conditional factory returning nine different
       closures, the ninth from two branches: the ninth
       closure weighs more than the eight returned once
       and takes the eighth guard at the call site the
       factory result fills. */
    {
        static char source[32768];
        RunResult hot;
        int step;
        source[0] = '\0';
        for (step = 1; step <= 9; step++) {
            append_factory(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION pick(IMMUTABLE VALUE kind: "
               "integer) RETURNS IMMUTABLE VALUE "
               "Function() RETURNS IMMUTABLE VALUE "
               "integer:\n");
        for (step = 1; step <= 9; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tIF kind EQUAL %d:\n"
                     "\t\tRETURN make%d()\n"
                     "\tEND\n",
                     step, step);
        }
        strcat(source,
               "\tRETURN make9()\n"
               "END FUNCTION pick\n");
        append_run_closure(source, sizeof source);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 9; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(pick(%d), 1))\n", step);
        }
        strcat(source,
               "\tprint(run(pick(9), 20000))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "1\n2\n3\n4\n5\n6\n7\n8\n9\n1800090000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 40,
            "frequent ninth factory closure still entered "
            "native frames");
#endif
    }

    /* A capture slot filled with nine different
       closures, the ninth at two creation sites: the
       inner call splices the ninth closure behind the
       first guard inside the wrapper splice. */
    {
        static char source[32768];
        RunResult hot;
        int step;
        source[0] = '\0';
        for (step = 1; step <= 9; step++) {
            append_factory(source, sizeof source, step);
        }
        strcat(source,
               "PRIVATE FUNCTION wrap(IMMUTABLE VALUE f: "
               "Function() RETURNS IMMUTABLE VALUE integer) "
               "RETURNS IMMUTABLE VALUE Function() RETURNS "
               "IMMUTABLE VALUE integer:\n"
               "\tRETURN ANONYMOUS FUNCTION CAPTURE "
               "IMMUTABLE VALUE f () RETURNS IMMUTABLE "
               "VALUE integer:\n"
               "\t\tRETURN f()\n"
               "\tEND\n"
               "END FUNCTION wrap\n");
        append_run_closure(source, sizeof source);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 9; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(wrap(make%d()), 1))\n",
                     step);
        }
        strcat(source,
               "\tprint(run(wrap(make9()), 20000))\n"
               "END FUNCTION main\n");
        hot = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING(
            "1\n2\n3\n4\n5\n6\n7\n8\n9\n1800090000\n",
            hot.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 40,
            "frequent ninth captured closure still "
            "entered native frames");
#endif
    }

    /* An error after a heap mutation in a frequent
       ninth candidate discards the mutation exactly as
       the retained copy does, the deferred alias read
       seeing the last written-back state. The ninth
       type fills the slot at three sites built by three
       different constructions of the same concrete
       type. */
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
        for (step = 1; step <= 8; step++) {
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
                     "\tPUBLIC FUNCTION label(IMMUTABLE "
                     "VALUE SELF: S%d) RETURNS IMMUTABLE "
                     "VALUE string:\n"
                     "\t\tRETURN \"x\"\n"
                     "\tEND FUNCTION label\n"
                     "END IMPLEMENT S%d\n",
                     step, step, step, step, step, step, step,
                     step);
        }
        strcat(source,
               "PRIVATE STRUCTURE S9:\n"
               "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
               "\tPRIVATE MUTABLE VALUE FIELD s: string\n"
               "END STRUCTURE S9\n"
               "IMPLEMENT Bump FOR S9:\n"
               "\tPUBLIC FUNCTION bump(MUTABLE VALUE "
               "SELF: S9) RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\t\tBIND \"z\" TO SELF.s\n"
               "\t\tBIND SELF.n + 1 TO SELF.n\n"
               "\t\tRETURN 10 / (2 - SELF.n)\n"
               "\tEND FUNCTION bump\n"
               "\tPUBLIC FUNCTION get(IMMUTABLE VALUE "
               "SELF: S9) RETURNS IMMUTABLE VALUE "
               "integer:\n"
               "\t\tRETURN SELF.n\n"
               "\tEND FUNCTION get\n"
               "\tPUBLIC FUNCTION label(IMMUTABLE VALUE "
               "SELF: S9) RETURNS IMMUTABLE VALUE "
               "string:\n"
               "\t\tRETURN SELF.s\n"
               "\tEND FUNCTION label\n"
               "END IMPLEMENT S9\n");
        strcat(source,
               "PRIVATE FUNCTION run(MUTABLE VALUE item: "
               "SHARED DYNAMIC Bump) RETURNS IMMUTABLE "
               "VALUE void:\n"
               "\tprint(item.bump())\n"
               "END FUNCTION run\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 8; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\trun(NEW S%d(n: 0) AS SHARED DYNAMIC "
                     "Bump)\n",
                     step);
        }
        strcat(source,
               "\trun(NEW S9(n: 0, s: \"x\") AS SHARED "
               "DYNAMIC Bump)\n"
               "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC "
               "Bump = NEW S9(n: 0, s: \"x\") AS SHARED "
               "DYNAMIC Bump\n"
               "\tMUTABLE VALUE VARIABLE alias: SHARED "
               "DYNAMIC Bump = c\n"
               "\tDEFER print(\"{alias.label()} "
               "{alias.get()}\")\n"
               "\trun(c)\n"
               "\trun(alias)\n"
               "END FUNCTION main\n");
        /* The first ninth-candidate calls write back
           label z and counter 1; the call through the
           alias replaces the label and counter, then
           errors, and both mutations are discarded, so
           the deferred alias read still sees z and 1. */
        expect_error_matches_vm(
            source,
            "1\n2\n3\n4\n5\n6\n7\n8\n10\n10\nz 1\n",
            "division by zero");
    }

    /* Forty distinct fillings of one slot, the fortieth
       at two sites: the filling search collects a
       bounded number of distinct fillings, so a filling
       past that bound keeps the shared helper with
       exact results, and no guard is ever wrong. */
    {
        static char source[65536];
        int step;
        source[0] = '\0';
        append_bump_trait(source, sizeof source);
        for (step = 1; step <= 40; step++) {
            append_bump_type(source, sizeof source, step);
        }
        append_run_dynamic(source, sizeof source);
        strcat(source,
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
               "VALUE void:\n");
        for (step = 1; step <= 40; step++) {
            size_t length = strlen(source);
            snprintf(source + length,
                     sizeof source - length,
                     "\tprint(run(NEW S%d(n: 0) AS SHARED "
                     "DYNAMIC Bump, 1))\n",
                     step);
        }
        strcat(source,
               "\tprint(run(NEW S40(n: 0) AS SHARED "
               "DYNAMIC Bump, 1))\n"
               "END FUNCTION main\n");
        expect_matches_vm(
            source,
            "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n13\n"
            "14\n15\n16\n17\n18\n19\n20\n21\n22\n23\n24\n"
            "25\n26\n27\n28\n29\n30\n31\n32\n33\n34\n35\n"
            "36\n37\n38\n39\n40\n40\n");
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
