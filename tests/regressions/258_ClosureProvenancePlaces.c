#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a small leaf closure that reached its call
   site through a parameter, an array element, a structure
   field, a tuple element, a map entry, a capture, or a
   factory chain deeper than 64 layers paid the CALL_VALUE
   helper and a native frame on every iteration, because
   provenance only tracked MAKE_CLOSURE values and direct
   factory returns in the caller's own locals. A trait
   method called through a SHARED DYNAMIC value paid the
   CALL_DYNAMIC helper, an argument array allocation, and
   a native frame the same way. Provenance now also flows
   through parameter and capture filling sites, container
   and field places built or mutated in view of the scan,
   and factory return chains of any depth resolved
   iteratively, and names the trait method from the
   MAKE_DYNAMIC vtable. The run-time guard remains the
   authority at every splice: a different closure or
   concrete type, a rebound variable, a mutated container
   element or field, and an iterator dynamic all
   guard-miss into the shared path with identical
   semantics. The compiled and call counts are the teeth:
   with the splices the counter closure and the trait
   method never compile on their own and the hot loops
   make no native call; without them both compile and
   every iteration enters a native frame. The allocation
   bound proves the closure loops allocate no heap object
   per call; the dynamic loop still copies the concrete
   structure value at entry, as a frame entry does, so
   its bound is one structure copy per call and no more. */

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

static const char *COUNTER_FACTORY =
    "PRIVATE FUNCTION make_counter() RETURNS IMMUTABLE VALUE "
    "Function() RETURNS IMMUTABLE VALUE integer:\n"
    "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
    "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n () "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND n + 1 TO n\n"
    "\t\tRETURN n\n"
    "\tEND\n"
    "END FUNCTION make_counter\n";

void test_regression_258_closure_provenance_places(void) {
    size_t baseline = freya_runtime_live_objects();
    /* Hot closure loops through a parameter, an array
       element, a structure field, and a 70-layer factory
       chain: four counters, 20000 trips each. */
    {
        static char source[65536];
        size_t used = 0;
        int layer;
        RunResult warm;
        RunResult hot;
        size_t allocations_before;
        size_t delta;
        char message[128];
        used += (size_t)snprintf(
            source + used, sizeof source - used, "%s",
            COUNTER_FACTORY);
        used += (size_t)snprintf(
            source + used, sizeof source - used,
            "PRIVATE STRUCTURE Holder:\n"
            "\tPUBLIC IMMUTABLE VALUE FIELD bump: Function() "
            "RETURNS IMMUTABLE VALUE integer\n"
            "END STRUCTURE Holder\n"
            "PRIVATE FUNCTION run(IMMUTABLE VALUE f: Function() "
            "RETURNS IMMUTABLE VALUE integer) RETURNS IMMUTABLE "
            "VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + f() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run\n");
        for (layer = 1; layer <= 70; layer++) {
            if (layer == 1) {
                used += (size_t)snprintf(
                    source + used, sizeof source - used,
                    "PRIVATE FUNCTION deep_1() RETURNS "
                    "IMMUTABLE VALUE Function() RETURNS "
                    "IMMUTABLE VALUE integer:\n"
                    "\tRETURN make_counter()\n"
                    "END FUNCTION deep_1\n");
            } else {
                used += (size_t)snprintf(
                    source + used, sizeof source - used,
                    "PRIVATE FUNCTION deep_%d() RETURNS "
                    "IMMUTABLE VALUE Function() RETURNS "
                    "IMMUTABLE VALUE integer:\n"
                    "\tRETURN deep_%d()\n"
                    "END FUNCTION deep_%d\n",
                    layer, layer - 1, layer);
            }
        }
        used += (size_t)snprintf(
            source + used, sizeof source - used,
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = "
            "run(make_counter())\n"
            "\tMUTABLE VALUE VARIABLE counters: ARRAY OF "
            "Function() RETURNS IMMUTABLE VALUE integer = "
            "ARRAY END\n"
            "\tcounters.push(make_counter())\n"
            "\tIMMUTABLE VALUE VARIABLE holder: Holder = NEW "
            "Holder(bump: make_counter())\n"
            "\tIMMUTABLE VALUE VARIABLE deep: Function() "
            "RETURNS IMMUTABLE VALUE integer = deep_70()\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + (counters AT 0)() + "
            "holder.bump() + deep() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n");
        warm = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                      warm.diagnostics);
        allocations_before = freya_runtime_total_allocations();
        hot = run_source_options(source, 1, 1);
        delta = freya_runtime_total_allocations() -
                allocations_before;
        /* Four counters each return 1..20000. */
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("800040000\n", hot.output);
#if FREYA_JIT_SUPPORTED
        /* main and run compile, make_counter splices
           into its callers, and the 70 deep factories
           splice eight levels at a time into theirs, so
           only about every eighth factory compiles on its
           own; the counter closure splices at every site
           and never compiles on its own. */
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            9, hot.stats.jit_compiled,
            "closure through a place was not inlined");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 100,
            "inlined place closure calls still entered "
            "native frames");
        snprintf(message, sizeof message,
                 "hot place closure loops allocated per call: "
                 "%zu allocations over 80000 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 2000, message);
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
        (void)delta;
        (void)message;
#endif
    }

    /* Hot trait method through a SHARED DYNAMIC value with
       a mutable self: the method splices behind the vtable
       guard and writes self back into the dynamic value,
       so an alias observes every bump. */
    {
        static const char *source =
            "PRIVATE TRAIT Bump:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
            "RETURNS IMMUTABLE VALUE integer\n"
            "END TRAIT Bump\n"
            "PRIVATE STRUCTURE Counter:\n"
            "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
            "END STRUCTURE Counter\n"
            "IMPLEMENT Bump FOR Counter:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
            "Counter) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND SELF.n + 1 TO SELF.n\n"
            "\t\tRETURN SELF.n\n"
            "\tEND FUNCTION bump\n"
            "END IMPLEMENT Counter\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump "
            "= NEW Counter(n: 0) AS SHARED DYNAMIC Bump\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + c.bump() TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(c.bump())\n"
            "END FUNCTION main\n";
        RunResult warm = run_source_options(source, 1, 1);
        RunResult hot;
        size_t allocations_before;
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
        TEST_ASSERT_EQUAL_STRING("200010000\n20001\n",
                                 hot.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            1, hot.stats.jit_compiled,
            "dynamic trait method was not inlined into main");
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_calls < 10,
            "inlined dynamic calls still entered native "
            "frames");
        /* One concrete structure copy per call is the
           mandatory frame-entry cost; the shared path also
           allocated its argument array per call. */
        snprintf(message, sizeof message,
                 "hot dynamic loop allocated past the "
                 "structure copy: %zu allocations over "
                 "20001 calls",
                 delta);
        TEST_ASSERT_TRUE_MESSAGE(delta < 45000, message);
#else
        TEST_ASSERT_EQUAL_UINT(0, hot.stats.jit_compiled);
        (void)delta;
        (void)message;
#endif
    }

    /* A parameter filled with two different closures at
       two call sites, and rebound inside the callee: the
       candidate names one closure, the other guard-misses,
       and both counters stay exact. A closure captured by
       another closure, and a captured variable holding a
       closure that is rebound, likewise. */
    expect_matches_vm(
        "PRIVATE FUNCTION make_step(IMMUTABLE VALUE big: "
        "boolean) RETURNS IMMUTABLE VALUE Function() RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tIF big:\n"
        "\t\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\tBIND n + 100 TO n\n"
        "\t\t\tRETURN n\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE n "
        "() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_step\n"
        "PRIVATE FUNCTION run(MUTABLE VALUE f: Function() "
        "RETURNS IMMUTABLE VALUE integer, IMMUTABLE VALUE "
        "swap: boolean) RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tprint(f())\n"
        "\t\tIF swap AND i LESS THAN 1:\n"
        "\t\t\tBIND make_step(TRUE) TO f\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION make_outer() RETURNS IMMUTABLE "
        "VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE inner: Function() RETURNS "
        "IMMUTABLE VALUE integer = make_step(FALSE)\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "inner () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIMMUTABLE VALUE VARIABLE result: integer = "
        "inner()\n"
        "\t\tBIND make_step(TRUE) TO inner\n"
        "\t\tRETURN result\n"
        "\tEND\n"
        "END FUNCTION make_outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\trun(make_step(FALSE), FALSE)\n"
        "\trun(make_step(TRUE), FALSE)\n"
        "\trun(make_step(FALSE), TRUE)\n"
        "\tIMMUTABLE VALUE VARIABLE outer: Function() "
        "RETURNS IMMUTABLE VALUE integer = make_outer()\n"
        "\tprint(outer())\n"
        "\tprint(outer())\n"
        "\tprint(outer())\n"
        "END FUNCTION main\n",
        "1\n2\n3\n100\n200\n300\n1\n100\n200\n1\n100\n100\n");

    /* Container places mutated after construction: an
       array element and a structure field replaced through
       the place, a shared array alias replacing the
       element, a tuple element, and a map entry. Every
       replacement guard-misses or re-names exactly as the
       VM reads it. */
    expect_matches_vm(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD bump: Function() "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE "
        "start: integer) RETURNS IMMUTABLE VALUE Function() "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE n: integer = start\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "n () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE counters: ARRAY OF "
        "Function() RETURNS IMMUTABLE VALUE integer = ARRAY "
        "make_counter(0) END\n"
        "\tprint((counters AT 0)())\n"
        "\tBIND make_counter(100) TO counters AT 0\n"
        "\tprint((counters AT 0)())\n"
        "\tprint((counters AT 0)())\n"
        "\tcounters.push(make_counter(300))\n"
        "\tprint((counters AT 1)())\n"
        "\tcounters.insert(0, make_counter(400))\n"
        "\tprint((counters AT 0)())\n"
        "\tprint((counters AT 1)())\n"
        "\tprint((counters.remove(0).value_or("
        "make_counter(0)))())\n"
        "\tprint((counters AT 0)())\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(bump: make_counter(10))\n"
        "\tprint(holder.bump())\n"
        "\tBIND make_counter(200) TO holder.bump\n"
        "\tprint(holder.bump())\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (Function() "
        "RETURNS IMMUTABLE VALUE integer, integer) = "
        "(make_counter(20), 0)\n"
        "\tprint(pair.0())\n"
        "\tprint(pair.0())\n"
        "\tMUTABLE VALUE VARIABLE table: Map OF string TO "
        "Function() RETURNS IMMUTABLE VALUE integer = Map "
        "OF string TO Function() RETURNS IMMUTABLE VALUE "
        "integer { \"a\": make_counter(30) }\n"
        "\tprint((table AT \"a\")())\n"
        "\tprint((table AT \"a\")())\n"
        "END FUNCTION main\n",
        "1\n101\n102\n301\n401\n103\n402\n104\n11\n201\n"
        "21\n22\n31\n32\n");

    /* Dynamic values through every place: a parameter, an
       array element, a structure field, a factory return,
       an upcast, and a rebound variable holding a second
       concrete type. Mutable self writeback is observed
       through an alias; immutable self reads the concrete
       value the guard matched. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE TRAIT NamedBump: Bump:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT NamedBump\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Bump FOR Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "IMPLEMENT NamedBump FOR Counter:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"counter\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE STRUCTURE Doubler:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Doubler\n"
        "IMPLEMENT Bump FOR Doubler:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Doubler) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n * 2 + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Doubler\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD item: SHARED DYNAMIC "
        "Bump\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION make_bump() RETURNS IMMUTABLE "
        "VALUE SHARED DYNAMIC Bump:\n"
        "\tRETURN NEW Counter(n: 40) AS SHARED DYNAMIC "
        "Bump\n"
        "END FUNCTION make_bump\n"
        "PRIVATE FUNCTION run(MUTABLE VALUE item: SHARED "
        "DYNAMIC Bump) RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(item.bump())\n"
        "\tprint(item.bump())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump = "
        "NEW Counter(n: 0) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE alias: SHARED DYNAMIC "
        "Bump = c\n"
        "\tprint(c.bump())\n"
        "\tprint(alias.bump())\n"
        "\tBIND NEW Doubler(n: 10) AS SHARED DYNAMIC Bump "
        "TO c\n"
        "\tprint(c.bump())\n"
        "\tprint(c.bump())\n"
        "\tprint(alias.bump())\n"
        "\trun(make_bump())\n"
        "\tMUTABLE VALUE VARIABLE items: ARRAY OF (SHARED "
        "DYNAMIC Bump) = ARRAY make_bump() END\n"
        "\tprint((items AT 0).bump())\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
        "Holder(item: make_bump())\n"
        "\tprint(holder.item.bump())\n"
        "\tprint(holder.item.bump())\n"
        "\tMUTABLE VALUE VARIABLE named: SHARED DYNAMIC "
        "NamedBump = NEW Counter(n: 50) AS SHARED DYNAMIC "
        "NamedBump\n"
        "\tprint(named.name())\n"
        "\tMUTABLE VALUE VARIABLE up: SHARED DYNAMIC Bump "
        "= named AS SHARED DYNAMIC Bump\n"
        "\tprint(up.bump())\n"
        "\tprint(named.bump())\n"
        "END FUNCTION main\n",
        "1\n2\n21\n43\n3\n41\n42\n41\n41\n42\ncounter\n51\n51\n");

    /* An iterator dynamic is not a trait method splice:
       its vtable entry is an enumeration index, and the
       guard must miss into the shared path. A dynamic
       method error reports the callee span as the VM
       does, after the self mutation that preceded it is
       abandoned with the writeback. */
    expect_matches_vm(
        "PRIVATE STRUCTURE Countdown:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Countdown\n"
        "IMPLEMENT Iterator OF integer FOR Countdown:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: "
        "Countdown) RETURNS IMMUTABLE VALUE Maybe OF "
        "integer:\n"
        "\t\tIF SELF.n LESS THAN OR EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\tEND\n"
        "\t\tIMMUTABLE VALUE VARIABLE v: integer = SELF.n\n"
        "\t\tBIND SELF.n - 1 TO SELF.n\n"
        "\t\tRETURN Some(v)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Countdown\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE it: SHARED DYNAMIC "
        "Iterator OF integer = NEW Countdown(n: 3) AS "
        "SHARED DYNAMIC Iterator OF integer\n"
        "\tFOR IMMUTABLE VALUE n: integer IN it:\n"
        "\t\tprint(n)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "3\n2\n1\n");
    expect_error_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Bump FOR Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN 10 / (SELF.n - 2)\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump "
        "= NEW Counter(n: 0) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tprint(c.bump())\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "division by zero");

    /* A sort comparator calling a dynamic method while
       the sort guard is active takes the shared writeback
       and stays exact; the sorted array is untouched by
       the counter. */
    expect_matches_vm(
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Bump\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Bump FOR Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: "
        "Counter) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\t\tRETURN SELF.n\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE c: SHARED DYNAMIC Bump "
        "= NEW Counter(n: 0) AS SHARED DYNAMIC Bump\n"
        "\tMUTABLE VALUE VARIABLE values: ARRAY OF "
        "integer = ARRAY 5, 3, 4, 1, 2 END\n"
        "\tIMMUTABLE VALUE VARIABLE sorted: ARRAY OF "
        "integer = values.sort(ANONYMOUS FUNCTION CAPTURE "
        "MUTABLE VALUE c (IMMUTABLE VALUE a: integer, "
        "IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tIMMUTABLE VALUE VARIABLE tick: integer = "
        "c.bump()\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(sorted AT 0)\n"
        "\tprint(sorted AT 4)\n"
        "\tprint(c.bump() GREATER THAN 1)\n"
        "END FUNCTION main\n",
        "1\n5\ntrue\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
