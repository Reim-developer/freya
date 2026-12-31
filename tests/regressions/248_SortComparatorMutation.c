#include <stdio.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: a comparator that mutated the array being
   sorted had the mutation silently overwritten - by the
   sorted spine swap into a SHARED shell, and by the place
   writeback for a bare array reached through a captured or
   reference binding. The mutation attempt is now a plain
   runtime error naming the sort comparator mutation, the
   sort installs nothing, and the array keeps its pre-sort
   contents, which the deferred prints below observe on the
   unwind. A bare copy and a different array are other
   arrays under value semantics and mutate freely. The teeth
   are behavior in the VM and the forced JIT: without the
   guard every mutation program sorts and prints "sorted"
   with the mutation gone. */

static void expect_mutation_error(const char *source) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("3\n3\n", jit.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics,
               "sort comparator mutated the array being sorted"),
        jit.diagnostics);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING("3\n3\n", vm.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(vm.diagnostics,
               "sort comparator mutated the array being sorted"),
        vm.diagnostics);
}

static void expect_output_both(const char *source,
                               const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

/* One mutation attempt inside the comparator of a sort of
   xs, declared by decl and captured as capture. The deferred
   prints run on the error unwind and pin the pre-sort
   length and first element. */
static void expect_attempt_error(const char *decl,
                                 const char *capture,
                                 const char *body) {
    char source[2048];
    snprintf(source, sizeof source,
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\t%s\n"
             "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
             "\tDEFER print(len(xs))\n"
             "\tDEFER print(xs AT 0)\n"
             "\txs.sort(ANONYMOUS FUNCTION CAPTURE %s, "
             "MUTABLE VALUE done (IMMUTABLE VALUE a: integer, "
             "IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE "
             "integer:\n"
             "\t\tIF NOT done:\n"
             "\t\t\tBIND TRUE TO done\n"
             "\t\t\t%s\n"
             "\t\tEND\n"
             "\t\tRETURN a - b\n"
             "\tEND)\n"
             "\tprint(\"sorted\")\n"
             "END FUNCTION main\n",
             decl, capture, body);
    expect_mutation_error(source);
}

void test_regression_248_sort_comparator_mutation(void) {
    static const char *shared_decl =
        "MUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = "
        "ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer";
    static const char *bare_decl =
        "MUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END";
    static const char *attempts[] = {
        "xs.push(99)",
        "print(xs.pop().value_or(0))",
        "xs.insert(0, 99)",
        "print(xs.remove(0).value_or(0))",
        "BIND 99 TO xs AT 0",
        "xs.clear()",
        "xs.reverse()",
        "xs.sort()",
        "xs.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE c: integer, "
        "IMMUTABLE VALUE d: integer) RETURNS IMMUTABLE VALUE "
        "integer THEN d - c)",
    };
    size_t i;
    for (i = 0; i < sizeof attempts / sizeof attempts[0]; i++) {
        expect_attempt_error(shared_decl, "MUTABLE VALUE xs",
                             attempts[i]);
        expect_attempt_error(bare_decl, "MUTABLE VALUE xs",
                             attempts[i]);
    }
    /* Rebinding the sorted binding itself. */
    expect_attempt_error(
        shared_decl, "MUTABLE VALUE xs",
        "BIND ARRAY 9, 9 END AS SHARED ARRAY OF integer TO xs");
    expect_attempt_error(bare_decl, "MUTABLE VALUE xs",
                         "BIND ARRAY 9, 9 END TO xs");

    /* A SHARED alias through an immutable binding. */
    expect_mutation_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = "
        "ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF "
        "integer = xs\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(xs))\n"
        "\tDEFER print(xs AT 0)\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE "
        "alias, MUTABLE VALUE done (IMMUTABLE VALUE a: integer, "
        "IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\talias.push(99)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");

    /* A reference parameter and a reference capture reach the
       bare sorted place. */
    expect_mutation_error(
        "PRIVATE FUNCTION poke(MUTABLE REFERENCE xs: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\txs.push(99)\n"
        "END FUNCTION poke\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(xs))\n"
        "\tDEFER print(xs AT 0)\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE xs, "
        "MUTABLE VALUE done (IMMUTABLE VALUE a: integer, "
        "IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tpoke(xs)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");
    expect_mutation_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE REFERENCE VARIABLE alias: ARRAY OF integer "
        "= xs\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(xs))\n"
        "\tDEFER print(xs AT 0)\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE REFERENCE "
        "alias, MUTABLE VALUE done (IMMUTABLE VALUE a: integer, "
        "IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\talias.push(99)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");

    /* A bare field place: the comparator pushes through the
       same place the sort storeback would overwrite, and
       binds an element of it. */
    expect_mutation_error(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder("
        "items: xs)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(holder.items))\n"
        "\tDEFER print(holder.items AT 0)\n"
        "\tholder.items.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE holder, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tholder.items.push(99)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");

    /* The inner comparator of a nested sort of a different
       array mutating the outer sorted array. */
    expect_mutation_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = "
        "ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE ys: ARRAY OF integer = "
        "ARRAY 30, 10, 20 END\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(xs))\n"
        "\tDEFER print(xs AT 0)\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE xs, "
        "MUTABLE VALUE ys, MUTABLE VALUE done (IMMUTABLE VALUE "
        "a: integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tys.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "xs (IMMUTABLE VALUE c: integer, IMMUTABLE VALUE d: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\t\txs.push(99)\n"
        "\t\t\t\tRETURN c - d\n"
        "\t\t\tEND)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");

    /* Other arrays mutate freely: a different array, a bare
       copy of the sorted spine, and a nested sort of a
       different array. A bare sort and a non-mutating
       comparator are unchanged. */
    expect_output_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 5, 4, 3, 2, 1, 9, 8, 7, 6, 0 END\n"
        "\tMUTABLE VALUE VARIABLE copy: ARRAY OF integer = xs\n"
        "\tMUTABLE VALUE VARIABLE ys: ARRAY OF integer = "
        "ARRAY 30, 10, 20 END\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "copy, MUTABLE VALUE ys, MUTABLE VALUE done (IMMUTABLE "
        "VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tcopy.push(99)\n"
        "\t\t\tBIND 88 TO copy AT 0\n"
        "\t\t\tys.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE c: "
        "integer, IMMUTABLE VALUE d: integer) RETURNS IMMUTABLE "
        "VALUE integer THEN c - d)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(xs AT 0)\n"
        "\tprint(xs AT 9)\n"
        "\tprint(len(copy))\n"
        "\tprint(copy AT 0)\n"
        "\tprint(ys AT 0)\n"
        "\txs.reverse()\n"
        "\txs.sort()\n"
        "\tprint(xs AT 0)\n"
        "END FUNCTION main\n",
        "0\n9\n11\n88\n10\n0\n");

    /* An ordinary comparator failure keeps its own error. */
    {
        RunResult jit = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
            "ARRAY 3, 1, 2 END\n"
            "\tDEFER print(len(xs))\n"
            "\txs.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: "
            "integer, IMMUTABLE VALUE b: integer) RETURNS "
            "IMMUTABLE VALUE integer:\n"
            "\t\tRETURN a / (b - b)\n"
            "\tEND)\n"
            "\tprint(\"sorted\")\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("3\n", jit.output);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(jit.diagnostics, "division by zero"),
            jit.diagnostics);
    }
}
