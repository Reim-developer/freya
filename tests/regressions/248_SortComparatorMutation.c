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
   arrays under value semantics and mutate freely, including
   a bare copy reached through another field, index, tuple,
   or payload place: exact place identity, not the shared
   spine, decides. Replacing or moving an ancestor place so
   the sorted place would change is the same mutation, while
   a sibling change that leaves the sorted place identical
   stands, at any ancestor depth. The teeth are behavior in
   the VM and the forced JIT: without the guard every
   mutation program sorts and prints "sorted" with the
   mutation gone, and with a
   spine-only guard every bare-copy program below fails. */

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


/* A Holder whose items and copy fields start as bare copies
   of one spine. Sorting sort_expr while the comparator runs
   body; a NULL expected means the mutation error with the
   pre-sort items observed by the deferred prints. */
static void expect_holder_case(const char *sort_expr,
                               const char *body,
                               const char *expected) {
    char source[4096];
    snprintf(source, sizeof source,
             "PRIVATE STRUCTURE Holder:\n"
             "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF "
             "integer\n"
             "\tPUBLIC MUTABLE VALUE FIELD copy: ARRAY OF "
             "integer\n"
             "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
             "END STRUCTURE Holder\n"
             "IMPLEMENT Holder:\n"
             "\tPUBLIC FUNCTION poke(MUTABLE VALUE SELF: Holder) "
             "RETURNS IMMUTABLE VALUE void:\n"
             "\t\tSELF.items.push(99)\n"
             "\tEND FUNCTION poke\n"
             "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Holder) "
             "RETURNS IMMUTABLE VALUE void:\n"
             "\t\tBIND SELF.count + 1 TO SELF.count\n"
             "\tEND FUNCTION bump\n"
             "END IMPLEMENT Holder\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n"
             "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
             "ARRAY 3, 1, 2 END\n"
             "\tMUTABLE VALUE VARIABLE holder: Holder = NEW "
             "Holder(items: xs, copy: xs, count: 7)\n"
             "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
             "\tDEFER print(len(holder.items))\n"
             "\tDEFER print(holder.items AT 0)\n"
             "\t%s.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
             "holder, MUTABLE VALUE done (IMMUTABLE VALUE a: "
             "integer, IMMUTABLE VALUE b: integer) RETURNS "
             "IMMUTABLE VALUE integer:\n"
             "\t\tIF NOT done:\n"
             "\t\t\tBIND TRUE TO done\n"
             "\t\t\t%s\n"
             "\t\tEND\n"
             "\t\tRETURN a - b\n"
             "\tEND)\n"
             "\tprint(holder.items AT 0)\n"
             "\tprint(len(holder.items))\n"
             "\tprint(len(holder.copy))\n"
             "\tprint(holder.copy AT 0)\n"
             "\tprint(holder.count)\n"
             "END FUNCTION main\n",
             sort_expr, body);
    if (expected == NULL) {
        expect_mutation_error(source);
    } else {
        expect_output_both(source, expected);
    }
}

/* An outer array whose two elements start as bare copies of
   one spine, plus a copy of the whole outer array. */
static void expect_outer_case(const char *sort_expr,
                              const char *capture,
                              const char *body,
                              const char *expected) {
    char source[4096];
    snprintf(source, sizeof source,
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n"
             "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
             "ARRAY 3, 1, 2 END\n"
             "\tMUTABLE VALUE VARIABLE outer: ARRAY OF (ARRAY OF "
             "integer) = ARRAY xs, xs END\n"
             "\tMUTABLE VALUE VARIABLE outer2: ARRAY OF (ARRAY OF "
             "integer) = outer\n"
             "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
             "\tDEFER print(len(outer AT 0))\n"
             "\tDEFER print((outer AT 0) AT 0)\n"
             "\t%s.sort(ANONYMOUS FUNCTION CAPTURE %s, MUTABLE "
             "VALUE done (IMMUTABLE VALUE a: integer, IMMUTABLE "
             "VALUE b: integer) RETURNS IMMUTABLE VALUE "
             "integer:\n"
             "\t\tIF NOT done:\n"
             "\t\t\tBIND TRUE TO done\n"
             "\t\t\t%s\n"
             "\t\tEND\n"
             "\t\tRETURN a - b\n"
             "\tEND)\n"
             "\tprint((outer AT 0) AT 0)\n"
             "\tprint(len(outer AT 0))\n"
             "\tprint(len(outer))\n"
             "END FUNCTION main\n",
             sort_expr, capture, body);
    if (expected == NULL) {
        expect_mutation_error(source);
    } else {
        expect_output_both(source, expected);
    }
}


/* A sorted SHARED shell at the leaf of a chain nested depth
   links deep, each link a shared map so building the chain
   stays shallow-copy cheap at any depth. The comparator
   replaces the root with a second chain of the same shape:
   preserving keeps the same shell at the leaf and changes
   only the root mark, so the replacement stands and the
   mark print proves it was installed; changing puts a
   different shell at the leaf, which is the E1010 mutation
   error with the pre-sort contents observed by the deferred
   prints. Depth past the written place-path bound and a
   hostile depth of five thousand links both prove identity,
   with no fixed route bound. */
static void expect_deep_ancestor_case(int depth, int preserving) {
    char source[4096];
    int jit;
    snprintf(
        source, sizeof source,
        "PRIVATE ENUMERATION Chain:\n"
        "\tLeaf(SHARED ARRAY OF integer)\n"
        "\tLink(SHARED Map OF string TO Chain)\n"
        "END ENUMERATION Chain\n"
        "PRIVATE FUNCTION build(IMMUTABLE VALUE depth: integer, "
        "IMMUTABLE VALUE leaf: SHARED ARRAY OF integer, "
        "IMMUTABLE VALUE mark: integer) RETURNS IMMUTABLE "
        "VALUE Chain:\n"
        "\tMUTABLE VALUE VARIABLE chain: Chain = "
        "Chain::Leaf(leaf)\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..depth:\n"
        "\t\tMUTABLE VALUE VARIABLE table: SHARED Map OF "
        "string TO Chain = Map OF string TO Chain { \"next\": "
        "chain } AS SHARED Map OF string TO Chain\n"
        "\t\tBIND Chain::Link(table) TO chain\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE marked: SHARED ARRAY OF "
        "integer = ARRAY mark END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE outer: SHARED Map OF string "
        "TO Chain = Map OF string TO Chain { \"next\": chain, "
        "\"mark\": Chain::Leaf(marked) } AS SHARED Map OF "
        "string TO Chain\n"
        "\tRETURN Chain::Link(outer)\n"
        "END FUNCTION build\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer "
        "= ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
        "%s"
        "\tMUTABLE VALUE VARIABLE root: Chain = build(%d, xs, "
        "7)\n"
        "\tMUTABLE VALUE VARIABLE replacement: Chain = "
        "build(%d, %s, 8)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(xs))\n"
        "\tDEFER print(xs AT 0)\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "root, MUTABLE VALUE replacement, MUTABLE VALUE done "
        "(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tBIND replacement TO root\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(xs AT 0)\n"
        "\tMATCH root:\n"
        "\t\tCASE Link(IMMUTABLE VALUE table):\n"
        "\t\t\tMATCH table.get(\"mark\").value_or("
        "Chain::Leaf(xs)):\n"
        "\t\t\t\tCASE Leaf(IMMUTABLE VALUE marked):\n"
        "\t\t\t\t\tprint(marked AT 0)\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE Link(IMMUTABLE VALUE ignored):\n"
        "\t\t\t\t\tprint(0)\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tCASE Leaf(IMMUTABLE VALUE ignored):\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        preserving
            ? ""
            : "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
              "integer = ARRAY 9 END AS SHARED ARRAY OF "
              "integer\n",
        depth, depth, preserving ? "xs" : "ys");
    for (jit = 1; jit >= 0; jit--) {
        RunResult result = run_source_options(source, jit, 1);
        if (preserving) {
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                          result.diagnostics);
            TEST_ASSERT_EQUAL_STRING("1\n8\n1\n3\n",
                                     result.output);
        } else {
            TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                          result.diagnostics);
            TEST_ASSERT_EQUAL_STRING("3\n3\n", result.output);
            TEST_ASSERT_NOT_NULL_MESSAGE(
                strstr(result.diagnostics, "error[E1010]"),
                result.diagnostics);
            TEST_ASSERT_NOT_NULL_MESSAGE(
                strstr(result.diagnostics,
                       "sort comparator mutated the array "
                       "being sorted"),
                result.diagnostics);
        }
    }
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


    /* Exact place identity: a bare copy at another field
       place mutates freely and keeps its mutation, whether
       the sorted receiver is the binding or the field place
       itself, and however the copy is reached. */
    expect_holder_case("xs", "holder.copy.push(77)",
                       "3\n3\n4\n3\n7\n3\n3\n");
    expect_holder_case("holder.items", "holder.copy.push(77)",
                       "1\n3\n4\n3\n7\n1\n3\n");
    expect_holder_case("holder.items",
                       "BIND 77 TO holder.copy AT 0",
                       "1\n3\n3\n77\n7\n1\n3\n");
    expect_holder_case("holder.items",
                       "BIND ARRAY 9, 8 END TO holder.copy",
                       "1\n3\n2\n9\n7\n1\n3\n");
    expect_holder_case(
        "holder.items",
        "MUTABLE REFERENCE VARIABLE r: ARRAY OF integer = "
        "holder.copy\n"
        "\t\t\tr.push(77)",
        "1\n3\n4\n3\n7\n1\n3\n");
    expect_holder_case(
        "holder.items",
        "MUTABLE VALUE VARIABLE h2: Holder = holder\n"
        "\t\t\th2.items.push(77)\n"
        "\t\t\tprint(len(h2.items))",
        "4\n1\n3\n3\n3\n7\n1\n3\n");
    /* Sibling and identity-preserving ancestor changes
       stand; promotion alone is not a mutation. */
    expect_holder_case("holder.items",
                       "BIND 8 TO holder.count",
                       "1\n3\n3\n3\n8\n1\n3\n");
    expect_holder_case("holder.items", "holder.bump()",
                       "1\n3\n3\n3\n8\n1\n3\n");
    expect_holder_case(
        "holder.items",
        "MUTABLE VALUE VARIABLE h2: Holder = holder\n"
        "\t\t\tBIND 8 TO h2.count\n"
        "\t\t\tBIND h2 TO holder",
        "1\n3\n3\n3\n8\n1\n3\n");
    expect_holder_case(
        "holder.items",
        "MUTABLE REFERENCE VARIABLE r: ARRAY OF integer = "
        "holder.items\n"
        "\t\t\tprint(len(r))",
        "3\n1\n3\n3\n3\n7\n1\n3\n");
    /* The actual field place, its reference alias, a
       self-copy writeback, and an ancestor replacement that
       changes the sorted place are the mutation. */
    expect_holder_case("holder.items",
                       "BIND 99 TO holder.items AT 0", NULL);
    expect_holder_case("holder.items",
                       "BIND ARRAY 9 END TO holder.items",
                       NULL);
    expect_holder_case(
        "holder.items",
        "MUTABLE REFERENCE VARIABLE r: ARRAY OF integer = "
        "holder.items\n"
        "\t\t\tr.push(99)",
        NULL);
    expect_holder_case(
        "holder.items",
        "MUTABLE REFERENCE VARIABLE h: Holder = holder\n"
        "\t\t\th.items.push(99)",
        NULL);
    expect_holder_case("holder.items", "holder.poke()", NULL);
    expect_holder_case(
        "holder.items",
        "BIND NEW Holder(items: ARRAY 9 END, copy: "
        "holder.copy, count: 1) TO holder",
        NULL);

    /* Index places: the sibling element copy, a copy of the
       whole outer array, and a copy made inside the
       comparator mutate freely; appending to the ancestor
       and removing or inserting past the sorted index leave
       the sorted place where it was. */
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "(outer AT 1).push(77)\n"
                      "\t\t\tprint(len(outer AT 1))",
                      "4\n1\n3\n2\n1\n3\n");
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer2",
                      "(outer2 AT 0).push(77)\n"
                      "\t\t\tprint(len(outer2 AT 0))",
                      "4\n1\n3\n2\n1\n3\n");
    expect_outer_case(
        "(outer AT 0)", "MUTABLE VALUE outer",
        "MUTABLE VALUE VARIABLE o2: ARRAY OF (ARRAY OF "
        "integer) = outer\n"
        "\t\t\t(o2 AT 0).push(77)\n"
        "\t\t\tprint(len(o2 AT 0))",
        "4\n1\n3\n2\n1\n3\n");
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "outer.push(ARRAY 7 END)",
                      "1\n3\n3\n1\n3\n");
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "outer.insert(1, ARRAY 7 END)",
                      "1\n3\n3\n1\n3\n");
    expect_outer_case(
        "(outer AT 0)", "MUTABLE VALUE outer",
        "print(outer.remove(1).value_or(ARRAY 0 END) AT 0)",
        "3\n1\n3\n1\n1\n3\n");
    expect_outer_case(
        "(outer AT 0)", "MUTABLE VALUE outer",
        "print(len(outer.pop().value_or(ARRAY 0 END)))",
        "3\n1\n3\n1\n1\n3\n");
    /* The actual index place and every ancestor operation
       that moves, removes, or replaces it are the
       mutation. */
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "(outer AT 0).push(99)", NULL);
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "BIND 99 TO (outer AT 0) AT 0", NULL);
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "BIND ARRAY 9 END TO outer AT 0", NULL);
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "outer.reverse()", NULL);
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "outer.clear()", NULL);
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "outer.insert(0, ARRAY 7 END)", NULL);
    expect_outer_case(
        "(outer AT 0)", "MUTABLE VALUE outer",
        "print(len(outer.remove(0).value_or(ARRAY 0 END)))",
        NULL);
    expect_outer_case(
        "(outer AT 1)", "MUTABLE VALUE outer",
        "print(len(outer.pop().value_or(ARRAY 0 END)))",
        NULL);
    expect_outer_case("(outer AT 0)", "MUTABLE VALUE outer",
                      "BIND ARRAY ARRAY 9 END END TO outer",
                      NULL);

    /* Payload places: a bare copy in another payload
       mutates freely while the binding or the payload place
       sorts; replacing the payload ancestor is the
       mutation. */
    expect_output_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE maybe: Maybe OF (ARRAY OF "
        "integer) = Some(xs)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "maybe, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tMATCH maybe:\n"
        "\t\t\t\tCASE Some(MUTABLE REFERENCE ys):\n"
        "\t\t\t\t\tys.push(77)\n"
        "\t\t\t\t\tprint(len(ys))\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE None:\n"
        "\t\t\t\t\tprint(0)\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(xs AT 0)\n"
        "END FUNCTION main\n",
        "4\n1\n");
    expect_output_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE maybe: Maybe OF (ARRAY OF "
        "integer) = Some(xs)\n"
        "\tMUTABLE VALUE VARIABLE other: Maybe OF (ARRAY OF "
        "integer) = Some(xs)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tMATCH maybe:\n"
        "\t\tCASE Some(MUTABLE REFERENCE ys):\n"
        "\t\t\tys.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE other, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\t\t\tIF NOT done:\n"
        "\t\t\t\t\tBIND TRUE TO done\n"
        "\t\t\t\t\tMATCH other:\n"
        "\t\t\t\t\t\tCASE Some(MUTABLE REFERENCE zs):\n"
        "\t\t\t\t\t\t\tzs.push(77)\n"
        "\t\t\t\t\t\t\tprint(len(zs))\n"
        "\t\t\t\t\t\tEND\n"
        "\t\t\t\t\t\tCASE None:\n"
        "\t\t\t\t\t\t\tprint(0)\n"
        "\t\t\t\t\t\tEND\n"
        "\t\t\t\t\tEND\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tRETURN a - b\n"
        "\t\t\tEND)\n"
        "\t\t\tprint(ys AT 0)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "4\n1\n");
    expect_mutation_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE maybe: Maybe OF (ARRAY OF "
        "integer) = Some(xs)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tMATCH maybe:\n"
        "\t\tCASE Some(MUTABLE REFERENCE ys):\n"
        "\t\t\tDEFER print(len(ys))\n"
        "\t\t\tDEFER print(ys AT 0)\n"
        "\t\t\tys.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE maybe, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\t\t\tIF NOT done:\n"
        "\t\t\t\t\tBIND TRUE TO done\n"
        "\t\t\t\t\tBIND None TO maybe\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tRETURN a - b\n"
        "\t\t\tEND)\n"
        "\t\t\tprint(\"sorted\")\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");

    /* A SHARED field place: a sibling change and an
       identity-preserving ancestor replacement stand;
       rebinding the field or replacing the ancestor with a
       different shell is the mutation. */
    expect_output_both(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF "
        "integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder("
        "items: ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer, "
        "count: 7)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tholder.items.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE holder, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tMUTABLE VALUE VARIABLE h2: Holder = holder\n"
        "\t\t\tBIND 8 TO h2.count\n"
        "\t\t\tBIND h2 TO holder\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(holder.items AT 0)\n"
        "\tprint(holder.count)\n"
        "END FUNCTION main\n",
        "1\n8\n");
    expect_mutation_error(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF "
        "integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder("
        "items: ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer, "
        "count: 7)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(holder.items))\n"
        "\tDEFER print(holder.items AT 0)\n"
        "\tholder.items.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE holder, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tBIND ARRAY 9 END AS SHARED ARRAY OF integer TO "
        "holder.items\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");

    /* Rebinding a mutable reference away from the sorted
       place is the mutation; rebinding it to the same place
       stands. */
    expect_mutation_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE ys: ARRAY OF integer = "
        "ARRAY 9, 8 END\n"
        "\tMUTABLE REFERENCE VARIABLE alias: ARRAY OF integer "
        "= xs\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(xs))\n"
        "\tDEFER print(xs AT 0)\n"
        "\talias.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "REFERENCE alias, MUTABLE VALUE ys, MUTABLE VALUE done "
        "(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tBIND ys TO alias\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");
    expect_output_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE REFERENCE VARIABLE alias: ARRAY OF integer "
        "= xs\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\talias.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "REFERENCE alias, MUTABLE VALUE xs, MUTABLE VALUE done "
        "(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tBIND xs TO alias\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(xs AT 0)\n"
        "\tprint(alias AT 0)\n"
        "END FUNCTION main\n",
        "1\n1\n");

    /* Tuple and reference-field places follow the same
       exact-place rule. */
    expect_output_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE pair: (ARRAY OF integer, "
        "ARRAY OF integer) = (xs, xs)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\t(pair.0).sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE pair, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\t(pair.1).push(77)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint((pair.0) AT 0)\n"
        "\tprint(len(pair.1))\n"
        "END FUNCTION main\n",
        "1\n4\n");
    expect_mutation_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE pair: (ARRAY OF integer, "
        "ARRAY OF integer) = (xs, xs)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(pair.0))\n"
        "\tDEFER print((pair.0) AT 0)\n"
        "\t(pair.0).sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "VALUE pair, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\t(pair.0).push(99)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");
    expect_output_both(
        "PRIVATE STRUCTURE Inner:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD copy: ARRAY OF integer\n"
        "END STRUCTURE Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD link: Inner\n"
        "END STRUCTURE Outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE inner: Inner = NEW Inner("
        "items: xs, copy: xs)\n"
        "\tMUTABLE VALUE VARIABLE outer: Outer = NEW Outer("
        "link: inner)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\touter.link.items.sort(ANONYMOUS FUNCTION CAPTURE "
        "MUTABLE VALUE inner, MUTABLE VALUE done (IMMUTABLE "
        "VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tinner.copy.push(77)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(inner.items AT 0)\n"
        "\tprint(len(inner.copy))\n"
        "END FUNCTION main\n",
        "1\n4\n");
    expect_mutation_error(
        "PRIVATE STRUCTURE Inner:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD copy: ARRAY OF integer\n"
        "END STRUCTURE Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD link: Inner\n"
        "END STRUCTURE Outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE inner: Inner = NEW Inner("
        "items: xs, copy: xs)\n"
        "\tMUTABLE VALUE VARIABLE outer: Outer = NEW Outer("
        "link: inner)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(inner.items))\n"
        "\tDEFER print(inner.items AT 0)\n"
        "\touter.link.items.sort(ANONYMOUS FUNCTION CAPTURE "
        "MUTABLE VALUE inner, MUTABLE VALUE done (IMMUTABLE "
        "VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tinner.items.push(99)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n");

    /* A nested sort whose comparator mutates a bare copy of
       the outer sorted array stands; mutating the outer
       array itself is the mutation. */
    expect_output_both(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE ys: ARRAY OF integer = "
        "ARRAY 30, 10, 20 END\n"
        "\tMUTABLE VALUE VARIABLE copy: ARRAY OF integer = xs\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE ys, "
        "MUTABLE VALUE copy, MUTABLE VALUE done (IMMUTABLE "
        "VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tys.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "copy (IMMUTABLE VALUE c: integer, IMMUTABLE VALUE d: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\t\tcopy.push(77)\n"
        "\t\t\t\tRETURN c - d\n"
        "\t\t\tEND)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(xs AT 0)\n"
        "\tprint(ys AT 0)\n"
        "\tprint(len(copy))\n"
        "END FUNCTION main\n",
        "1\n10\n6\n");
    expect_mutation_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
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


    /* An ancestor chain deeper than the written place-path
       bound: replacing the root so the sorted place changes
       still blocks, because the route search follows
       identity past the bound. */
    expect_mutation_error(
        "PRIVATE ENUMERATION Chain:\n"
        "\tLeaf(ARRAY OF integer)\n"
        "\tLink(Chain)\n"
        "END ENUMERATION Chain\n"
        "PRIVATE FUNCTION sort_leaf(MUTABLE REFERENCE node: "
        "Chain, MUTABLE REFERENCE root: Chain, MUTABLE "
        "REFERENCE done: boolean) RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMATCH node:\n"
        "\t\tCASE Link(MUTABLE REFERENCE inner):\n"
        "\t\t\tsort_leaf(inner, root, done)\n"
        "\t\tEND\n"
        "\t\tCASE Leaf(MUTABLE REFERENCE ys):\n"
        "\t\t\tDEFER print(len(ys))\n"
        "\t\t\tDEFER print(ys AT 0)\n"
        "\t\t\tys.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
        "REFERENCE root, MUTABLE REFERENCE done (IMMUTABLE "
        "VALUE a: integer, IMMUTABLE VALUE b: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\t\t\tIF NOT done:\n"
        "\t\t\t\t\tBIND TRUE TO done\n"
        "\t\t\t\t\tBIND Chain::Leaf(ARRAY 9 END) TO root\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tRETURN a - b\n"
        "\t\t\tEND)\n"
        "\t\t\tprint(\"sorted\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION sort_leaf\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE chain: Chain = "
        "Chain::Leaf(xs)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..90:\n"
        "\t\tBIND Chain::Link(chain) TO chain\n"
        "\tEND\n"
        "\tsort_leaf(chain, chain, done)\n"
        "END FUNCTION main\n");

    /* Deep ancestor replacement: identity preserved at the
       leaf stands past the written place-path bound and at
       a hostile depth, and identity changed there is the
       E1010 mutation error. */
    expect_deep_ancestor_case(90, 1);
    expect_deep_ancestor_case(90, 0);
    expect_deep_ancestor_case(5000, 1);
    expect_deep_ancestor_case(5000, 0);

    /* A cyclic ancestor: the route search visited set keeps
       the shared cycle finite, and an identity-preserving
       replacement of the cyclic root stands. */
    expect_output_both(
        "PRIVATE ENUMERATION Chain:\n"
        "\tLeaf(SHARED ARRAY OF integer)\n"
        "\tLink(SHARED Map OF string TO Chain)\n"
        "END ENUMERATION Chain\n"
        "PRIVATE FUNCTION build(IMMUTABLE VALUE leaf: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE mark: integer) "
        "RETURNS IMMUTABLE VALUE Chain:\n"
        "\tMUTABLE VALUE VARIABLE marked: SHARED ARRAY OF "
        "integer = ARRAY mark END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE table: SHARED Map OF string "
        "TO Chain = Map OF string TO Chain { \"leaf\": "
        "Chain::Leaf(leaf), \"mark\": Chain::Leaf(marked) } AS "
        "SHARED Map OF string TO Chain\n"
        "\tMUTABLE VALUE VARIABLE root: Chain = "
        "Chain::Link(table)\n"
        "\ttable.insert(\"self\", root)\n"
        "\tRETURN root\n"
        "END FUNCTION build\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer "
        "= ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE root: Chain = build(xs, 7)\n"
        "\tMUTABLE VALUE VARIABLE replacement: Chain = "
        "build(xs, 8)\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "root, MUTABLE VALUE replacement, MUTABLE VALUE done "
        "(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tBIND replacement TO root\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(xs AT 0)\n"
        "\tMATCH root:\n"
        "\t\tCASE Link(IMMUTABLE VALUE table):\n"
        "\t\t\tMATCH table.get(\"mark\").value_or("
        "Chain::Leaf(xs)):\n"
        "\t\t\t\tCASE Leaf(IMMUTABLE VALUE marked):\n"
        "\t\t\t\t\tprint(marked AT 0)\n"
        "\t\t\t\tEND\n"
        "\t\t\t\tCASE Link(IMMUTABLE VALUE ignored):\n"
        "\t\t\t\t\tprint(0)\n"
        "\t\t\t\tEND\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tCASE Leaf(IMMUTABLE VALUE ignored):\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "1\n8\n");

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
