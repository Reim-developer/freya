#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: a trait implement for a bare container and a
   trait implement for the SHARED form of the same container
   are distinct implements. They may coexist, and direct
   dispatch, generic bounds, supertraits, Convert, operators,
   Iterator, FOR iteration, iterator adapters, AS SHARED
   DYNAMIC conversion, and reflection over a dynamic value all select the
   exact form with no bare/SHARED fallback. A duplicate in
   the same form, including a generic pattern that overlaps a
   concrete receiver, is a plain error naming that form.
   The same round closes a FOREIGN hole: a type alias for a
   SHARED ARRAY, Map, Set, or DYNAMIC value used as a foreign
   parameter was not expanded before the C ABI check, so the
   declaration was accepted and only a call failed at
   runtime. Parameter types are now validated and aliases
   expanded before the FOREIGN checks, and every container
   or dynamic form crossing the boundary, directly, through
   an alias or alias chain, inside a represented structure,
   inside a callback, or in a variadic tail, is a plain
   checker error naming the expanded exact form. Supported
   neighboring types still cross to a real compiled C
   helper. The teeth are behavioral in the VM and the JIT:
   on the previous surface the container implements are
   rejected and the alias foreign declaration is accepted. */

static void expect_both_modes(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

static void expect_plain_error(const char *source,
                               const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    /* Plain errors only: no migration hint. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write SHARED"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write ARRAY"));
}

static const char *show_head =
    "PRIVATE TRAIT Show:\n"
    "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
    "RETURNS IMMUTABLE VALUE string\n"
    "END TRAIT Show\n";

static char source_buffer[16384];

static void expect_both_modes2(const char *first,
                               const char *second,
                               const char *expected) {
    snprintf(source_buffer, sizeof source_buffer, "%s%s", first,
             second);
    expect_both_modes(source_buffer, expected);
}

static const char *with_show_head(const char *body) {
    snprintf(source_buffer, sizeof source_buffer, "%s%s",
             show_head, body);
    return source_buffer;
}

#if defined(_WIN32)
static void check_compiled_c_helper(void) {
    /* The helper library is built with cc -shared; the MSVC
       route for supported foreign types is covered by the
       representation and qsort callback regressions. */
}
#else
#include <dlfcn.h>
#include <unistd.h>

static void check_compiled_c_helper(void) {
    char dir[] = "/tmp/freya-regression-247-XXXXXX";
    char command[2048];
    char source[4096];
    RunResult result;

    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    snprintf(command, sizeof command,
             "cat > %s/lib.c <<'C'\n"
             "#include <stdint.h>\n"
             "#include <string.h>\n"
             "struct Pair { int64_t x; int64_t y; };\n"
             "int64_t neighbor_sum(int64_t x, const char *s, "
             "struct Pair pair, int64_t (*cb)(int64_t)) {\n"
             "    return x + (int64_t)strlen(s) + pair.x * 100 + "
             "pair.y + cb(3);\n"
             "}\n"
             "C\n"
             "cc -shared -fPIC %s/lib.c -o %s/libneighbor.so",
             dir, dir, dir);
    TEST_ASSERT_EQUAL_INT(0, system(command));
    {
        char path[512];
        void *handle;
        snprintf(path, sizeof path, "%s/libneighbor.so", dir);
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle == NULL) {
            return;
        }
        dlclose(handle);
    }
    snprintf(source, sizeof source,
             "PRIVATE TYPE Count = integer\n"
             "ANNOTATIONS\n"
             "\tREPRESENTATION(C)\n"
             "END\n"
             "PRIVATE STRUCTURE NeighborPair:\n"
             "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
             "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
             "END STRUCTURE NeighborPair\n"
             "PRIVATE TYPE NeighborPairAlias = NeighborPair\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION neighbor_sum("
             "IMMUTABLE VALUE x: Count, IMMUTABLE VALUE s: string, "
             "IMMUTABLE VALUE pair: NeighborPairAlias, IMMUTABLE VALUE cb: "
             "Function(IMMUTABLE VALUE Count) RETURNS IMMUTABLE "
             "VALUE Count) RETURNS IMMUTABLE VALUE Count FROM "
             "LIBRARY \"%s/libneighbor.so\" SYMBOL \"neighbor_sum\"\n"
             "PRIVATE FUNCTION triple(IMMUTABLE VALUE x: integer) "
             "RETURNS IMMUTABLE VALUE integer:\n"
             "\tRETURN x * 3\n"
             "END FUNCTION triple\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(UNSAFE neighbor_sum(10, \"freya\", "
             "NEW NeighborPair(x: 2, y: 3), triple))\n"
             "END FUNCTION main\n",
             dir);
    result = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("227\n", result.output);
    result = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("227\n", result.output);
}
#endif

void test_regression_247_trait_shared_foreign(void) {
    /* Bare and SHARED ARRAY, Map, and Set implements
       coexist; generic patterns, a default method, a
       supertrait, bounds, and dynamic conversion all use
       the exact form. */
    expect_both_modes2(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Label:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "\tPUBLIC FUNCTION shout(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF.label() + \"!\"\n"
        "\t  END FUNCTION shout\n"
        "END TRAIT Label\n"
        "PRIVATE TRAIT Named: Label:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "GENERIC IMPLEMENT Label FOR ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: ARRAY OF "
        "T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare array\"\n"
        "\t  END FUNCTION label\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Label FOR SHARED ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared array\"\n"
        "\t  END FUNCTION label\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Label FOR Map OF K TO V WHERE K: "
        "Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: Map OF K "
        "TO V) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare map\"\n"
        "\t  END FUNCTION label\n"
        "END IMPLEMENT Map\n"
        "GENERIC IMPLEMENT Label FOR SHARED Map OF K TO V WHERE "
        "K: Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SHARED "
        "Map OF K TO V) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared map\"\n"
        "\t  END FUNCTION label\n"
        "END IMPLEMENT Map\n"
        "GENERIC IMPLEMENT Label FOR Set OF T WHERE T: Hash:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: Set OF T) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare set\"\n"
        "\t  END FUNCTION label\n"
        "END IMPLEMENT Set\n"
        "GENERIC IMPLEMENT Label FOR SHARED Set OF T WHERE T: "
        "Hash:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SHARED "
        "Set OF T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared set\"\n"
        "\t  END FUNCTION label\n"
        "END IMPLEMENT Set\n"
        ,
        "IMPLEMENT Named FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"named shared\"\n"
        "\t  END FUNCTION name\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE GENERIC FUNCTION describe(IMMUTABLE VALUE "
        "value: T) WHERE T: Label RETURNS IMMUTABLE VALUE "
        "string:\n"
        "\tRETURN value.shout()\n"
        "END FUNCTION describe\n"
        "PRIVATE GENERIC FUNCTION label_array(IMMUTABLE VALUE "
        "xs: ARRAY OF T) WHERE T: typing::AnyType RETURNS "
        "IMMUTABLE VALUE string:\n"
        "\tRETURN xs.label()\n"
        "END FUNCTION label_array\n"
        "PRIVATE GENERIC FUNCTION label_shared(IMMUTABLE VALUE "
        "xs: SHARED ARRAY OF T) WHERE T: typing::AnyType "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN xs.label()\n"
        "END FUNCTION label_shared\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY "
        "\"a\" END\n"
        "\tIMMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF string "
        "= xs AS SHARED ARRAY OF string\n"
        "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO "
        "integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tIMMUTABLE VALUE VARIABLE sm: SHARED Map OF string TO "
        "integer = m AS SHARED Map OF string TO integer\n"
        "\tIMMUTABLE VALUE VARIABLE st: Set OF integer = Set OF "
        "integer { 1 }\n"
        "\tIMMUTABLE VALUE VARIABLE sst: SHARED Set OF integer "
        "= st AS SHARED Set OF integer\n"
        "\tprint(xs.shout())\n"
        "\tprint(ys.shout())\n"
        "\tprint(m.label())\n"
        "\tprint(sm.label())\n"
        "\tprint(st.label())\n"
        "\tprint(sst.label())\n"
        "\tprint(describe OF (ARRAY OF string)(xs))\n"
        "\tprint(describe OF (SHARED Map OF string TO "
        "integer)(sm))\n"
        "\tprint(label_array OF string(xs))\n"
        "\tprint(label_shared OF string(ys))\n"
        "\tIMMUTABLE VALUE VARIABLE ints: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tprint(ints.name())\n"
        "\tIMMUTABLE VALUE VARIABLE dyn_bare: SHARED DYNAMIC "
        "Label = xs AS SHARED DYNAMIC Label\n"
        "\tIMMUTABLE VALUE VARIABLE dyn_shared: SHARED DYNAMIC "
        "Label = ys AS SHARED DYNAMIC Label\n"
        "\tprint(dyn_bare.label())\n"
        "\tprint(dyn_shared.label())\n"
        "END FUNCTION main\n",
        "bare array!\nshared array!\nbare map\nshared map\n"
        "bare set\nshared set\nbare array!\nshared map!\n"
        "bare array\nshared array\nnamed shared\n"
        "bare array\nshared array\n");

    /* Mutable SELF writes back to the bare binding only;
       through SHARED and through a dynamic value wrapping
       the SHARED form, every alias observes the mutation.
       Convert and the operator traits dispatch on the exact
       form; cross-form EQUAL remains contents equality. */
    expect_both_modes2(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Bump:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE void\n"
        "END TRAIT Bump\n"
        "IMPLEMENT Bump FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF AT 0 + 1 TO SELF AT 0\n"
        "\t  END FUNCTION bump\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Bump FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF AT 0 + 10 TO SELF AT 0\n"
        "\t  END FUNCTION bump\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT typing::Convert OF string FOR ARRAY "
        "OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: ARRAY "
        "OF T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare convert\"\n"
        "\t  END FUNCTION convert\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT typing::Convert OF string FOR "
        "SHARED ARRAY OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: "
        "SHARED ARRAY OF T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared convert\"\n"
        "\t  END FUNCTION convert\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Add FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION add(IMMUTABLE VALUE SELF: ARRAY OF "
        "integer, IMMUTABLE VALUE other: ARRAY OF integer) "
        "RETURNS IMMUTABLE VALUE ARRAY OF integer:\n"
        "\t\tRETURN ARRAY SELF AT 0 + other AT 0 END\n"
        "\t  END FUNCTION add\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Add FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION add(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE other: SHARED ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE SHARED ARRAY OF "
        "integer:\n"
        "\t\tRETURN ARRAY SELF AT 0 + other AT 0 + 100 END AS "
        "SHARED ARRAY OF integer\n"
        "\t  END FUNCTION add\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Neg FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION neg(IMMUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE ARRAY OF integer:\n"
        "\t\tRETURN ARRAY 0 - SELF AT 0 END\n"
        "\t  END FUNCTION neg\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Neg FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION neg(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE SHARED "
        "ARRAY OF integer:\n"
        "\t\tRETURN ARRAY 0 - SELF AT 0 - 100 END AS SHARED "
        "ARRAY OF integer\n"
        "\t  END FUNCTION neg\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Eq FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION eq(IMMUTABLE VALUE SELF: ARRAY OF "
        "integer, IMMUTABLE VALUE other: ARRAY OF integer) "
        "RETURNS IMMUTABLE VALUE boolean:\n"
        "\t\tRETURN FALSE\n"
        "\t  END FUNCTION eq\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Eq FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION eq(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE other: SHARED ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE boolean:\n"
        "\t\tRETURN TRUE\n"
        "\t  END FUNCTION eq\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Ord FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION cmp(IMMUTABLE VALUE SELF: ARRAY OF "
        "integer, IMMUTABLE VALUE other: ARRAY OF integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\t  END FUNCTION cmp\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Ord FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION cmp(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE other: SHARED ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 0 - 1\n"
        "\t  END FUNCTION cmp\n"
        "END IMPLEMENT ARRAY\n"
        ,
        "PRIVATE GENERIC FUNCTION twice(IMMUTABLE VALUE value: "
        "T) WHERE T: Add RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value + value\n"
        "END FUNCTION twice\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY "
        "1 END\n"
        "\tIMMUTABLE VALUE VARIABLE xalias: ARRAY OF integer = "
        "xs\n"
        "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF integer "
        "= ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE yalias: SHARED ARRAY OF "
        "integer = ys\n"
        "\txs.bump()\n"
        "\tys.bump()\n"
        "\tprint(xs AT 0)\n"
        "\tprint(xalias AT 0)\n"
        "\tprint(yalias AT 0)\n"
        "\tMUTABLE VALUE VARIABLE dyn: SHARED DYNAMIC Bump = "
        "ys AS SHARED DYNAMIC Bump\n"
        "\tdyn.bump()\n"
        "\tprint(yalias AT 0)\n"
        "\tprint(xs AS string)\n"
        "\tprint(ys AS string)\n"
        "\tprint((xs + xs) AT 0)\n"
        "\tprint((ys + ys) AT 0)\n"
        "\tprint(twice OF (ARRAY OF integer)(xs) AT 0)\n"
        "\tprint(twice OF (SHARED ARRAY OF integer)(ys) AT 0)\n"
        "\tprint((-xs) AT 0)\n"
        "\tprint((-ys) AT 0)\n"
        "\tprint(xs EQUAL xs)\n"
        "\tprint(ys EQUAL ARRAY 999 END AS SHARED ARRAY OF "
        "integer)\n"
        "\tprint(ARRAY 2 END EQUAL ARRAY 2 END AS SHARED ARRAY "
        "OF integer)\n"
        "\tprint(xs LESS THAN xs)\n"
        "\tprint(ys LESS THAN ys)\n"
        "END FUNCTION main\n",
        "2\n1\n11\n21\nbare convert\nshared convert\n4\n"
        "142\n4\n142\n-2\n-121\nfalse\ntrue\ntrue\nfalse\n"
        "true\n");

    /* Alias receivers, nested exact forms, a generic
       structure element, and Iterator implements: next, a
       bound, and dynamic Iterator conversion use the exact
       implement. FOR over a form with no Iterator
       implement keeps builtin container iteration. */
    expect_both_modes2(
        "FROM std IMPORT typing\n"
        "PRIVATE TYPE Ints = SHARED ARRAY OF integer\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR Ints:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Ints) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"alias shared\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT Ints\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Show FOR ARRAY OF (SHARED ARRAY OF "
        "T) WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF "
        "(SHARED ARRAY OF T)) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"nested bare shared\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Show FOR SHARED ARRAY OF (ARRAY OF "
        "T) WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF (ARRAY OF T)) RETURNS IMMUTABLE VALUE "
        "string:\n"
        "\t\tRETURN \"nested shared bare\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Show FOR ARRAY OF (Box OF T) WHERE "
        "T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF "
        "(Box OF T)) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"box array\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        ,
        "IMPLEMENT Iterator OF string FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tRETURN Some(\"bare next\")\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Iterator OF string FOR SHARED ARRAY OF "
        "integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe OF "
        "string:\n"
        "\t\tRETURN Some(\"shared next\")\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE GENERIC FUNCTION first(IMMUTABLE VALUE value: "
        "T) WHERE T: Iterator OF string RETURNS IMMUTABLE "
        "VALUE string:\n"
        "\tMUTABLE VALUE VARIABLE it: T = value\n"
        "\tRETURN it.next().value_or(\"none\")\n"
        "END FUNCTION first\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY "
        "1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE ys: Ints = xs AS SHARED "
        "ARRAY OF integer\n"
        "\tprint(xs.show())\n"
        "\tprint(ys.show())\n"
        "\tIMMUTABLE VALUE VARIABLE nested1: ARRAY OF (SHARED "
        "ARRAY OF integer) = ARRAY ys END\n"
        "\tIMMUTABLE VALUE VARIABLE nested2: SHARED ARRAY OF "
        "(ARRAY OF integer) = ARRAY xs END AS SHARED ARRAY OF "
        "(ARRAY OF integer)\n"
        "\tprint(nested1.show())\n"
        "\tprint(nested2.show())\n"
        "\tIMMUTABLE VALUE VARIABLE boxes: ARRAY OF (Box OF "
        "integer) = ARRAY NEW Box OF integer(value: 1) END\n"
        "\tprint(boxes.show())\n"
        "\tprint(xs.next().value_or(\"none\"))\n"
        "\tprint(ys.next().value_or(\"none\"))\n"
        "\tprint(first OF (ARRAY OF integer)(xs))\n"
        "\tprint(first OF (SHARED ARRAY OF integer)(ys))\n"
        "\tMUTABLE VALUE VARIABLE dyn_bare: SHARED DYNAMIC "
        "Iterator OF string = xs AS SHARED DYNAMIC Iterator "
        "OF string\n"
        "\tMUTABLE VALUE VARIABLE dyn_shared: SHARED DYNAMIC "
        "Iterator OF string = ys AS SHARED DYNAMIC Iterator "
        "OF string\n"
        "\tprint(dyn_bare.next().value_or(\"none\"))\n"
        "\tprint(dyn_shared.next().value_or(\"none\"))\n"
        "\tIMMUTABLE VALUE VARIABLE flags: ARRAY OF boolean "
        "= ARRAY TRUE, FALSE END\n"
        "\tIMMUTABLE VALUE VARIABLE shared_flags: SHARED "
        "ARRAY OF boolean = flags AS SHARED ARRAY OF "
        "boolean\n"
        "\tFOR IMMUTABLE VALUE flag: boolean IN flags:\n"
        "\t\tprint(flag)\n"
        "\t  END\n"
        "\tFOR IMMUTABLE VALUE flag: boolean IN "
        "shared_flags:\n"
        "\t\tprint(flag)\n"
        "\t  END\n"
        "END FUNCTION main\n",
        "bare\nalias shared\nnested bare shared\n"
        "nested shared bare\nbox array\nbare next\n"
        "shared next\nbare next\nshared next\nbare next\n"
        "shared next\ntrue\nfalse\ntrue\nfalse\n");

    /* FOR over a container with an exact-form Iterator
       implement dispatches that implement in the VM and
       the JIT: the loop variable takes the implement Item
       type, a named bare container advances in place, a
       SHARED container drains through its alias, and a
       form with no implement keeps builtin iteration. */
    expect_both_modes(
        "FROM std IMPORT typing\n"
        "IMPLEMENT Iterator OF string FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tMATCH SELF.pop():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\t\tRETURN Some(\"bare\")\n"
        "\t\t\t  END\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN None\n"
        "\t\t\t  END\n"
        "\t\t  END\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Iterator OF string FOR SHARED ARRAY OF "
        "integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe OF "
        "string:\n"
        "\t\tMATCH SELF.pop():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\t\tRETURN Some(\"shared\")\n"
        "\t\t\t  END\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN None\n"
        "\t\t\t  END\n"
        "\t\t  END\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Iterator OF string FOR Map OF K "
        "TO V WHERE K: Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Map OF K "
        "TO V) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tIF len(SELF) EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\t  END\n"
        "\t\tSELF.clear()\n"
        "\t\tRETURN Some(\"map once\")\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT Map\n"
        "IMPLEMENT Iterator OF integer FOR Set OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Set OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tIF len(SELF) EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\t  END\n"
        "\t\tIMMUTABLE VALUE VARIABLE first: integer = "
        "SELF.elements() AT 0\n"
        "\t\tSELF.remove(first)\n"
        "\t\tRETURN Some(first + 100)\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT Set\n"
        "PRIVATE GENERIC FUNCTION drain(IMMUTABLE VALUE "
        "value: T) WHERE T: Iterator OF string RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE it: T = value\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 0\n"
        "\tFOR IMMUTABLE VALUE s: string IN it:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t  END\n"
        "\tRETURN count\n"
        "END FUNCTION drain\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tFOR IMMUTABLE VALUE s: string IN xs:\n"
        "\t\tprint(s)\n"
        "\t\tBREAK\n"
        "\t  END\n"
        "\tprint(len(xs))\n"
        "\tFOR IMMUTABLE VALUE s: string IN xs:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(xs))\n"
        "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
        "integer = ARRAY 1, 2 END AS SHARED ARRAY OF "
        "integer\n"
        "\tIMMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF "
        "integer = ys\n"
        "\tFOR IMMUTABLE VALUE s: string IN ys:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(alias))\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
        "integer = Map OF string TO integer { \"a\": 1, "
        "\"b\": 2 }\n"
        "\tFOR IMMUTABLE VALUE s: string IN m:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(m))\n"
        "\tMUTABLE VALUE VARIABLE st: Set OF integer = Set "
        "OF integer { 3, 1 }\n"
        "\tFOR IMMUTABLE VALUE n: integer IN st:\n"
        "\t\tprint(n)\n"
        "\t  END\n"
        "\tprint(len(st))\n"
        "\tMUTABLE VALUE VARIABLE m2: Map OF string TO "
        "integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tprint(drain OF (Map OF string TO integer)(m2))\n"
        "\tIMMUTABLE VALUE VARIABLE shared_set: SHARED Set "
        "OF integer = Set OF integer { 7, 8 } AS SHARED Set "
        "OF integer\n"
        "\tFOR IMMUTABLE VALUE n: integer IN shared_set:\n"
        "\t\tprint(n)\n"
        "\t  END\n"
        "END FUNCTION main\n",
        "bare\n1\nbare\n0\nshared\nshared\n0\nmap once\n0\n"
        "103\n101\n0\n1\n7\n8\n");

    /* FOR dispatch errors are plain: an immutable named
       container cannot advance through mutable SELF, a
       REFERENCE loop variable has no element place to
       alias, and the loop variable type is the implement
       Item, not the container element. */
    expect_plain_error(
        "IMPLEMENT Iterator OF string FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tRETURN None\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tFOR IMMUTABLE VALUE s: string IN xs:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "END FUNCTION main\n",
        "iterator 'xs' is immutable");
    expect_plain_error(
        "IMPLEMENT Iterator OF string FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tRETURN None\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tFOR IMMUTABLE REFERENCE s: string IN xs:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "END FUNCTION main\n",
        "for reference requires an array of element places");
    expect_plain_error(
        "IMPLEMENT Iterator OF string FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tRETURN None\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tFOR IMMUTABLE VALUE n: integer IN xs:\n"
        "\t\tprint(n)\n"
        "\t  END\n"
        "END FUNCTION main\n",
        "loop variable type mismatch: expected string");

    /* Iterator adapters on a container dispatch the
       exact-form Iterator implement: the adapter element
       type is the implement Item, a bare adapter owns its
       copy so the source binding does not advance, a
       SHARED adapter drains through the alias, a generic
       Map and a Set implement dispatch, zip dispatches
       its argument implement, an abstract Iterator bound
       instantiated with a container dispatches, and a
       form with no implement keeps builtin snapshot
       iteration. A plain core method such as push is not
       captured by the implement. */
    expect_both_modes(
        "FROM std IMPORT typing\n"
        "IMPLEMENT Iterator OF string FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tMATCH SELF.pop():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\t\tRETURN Some(\"bare\")\n"
        "\t\t\t  END\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN None\n"
        "\t\t\t  END\n"
        "\t\t  END\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Iterator OF string FOR SHARED ARRAY OF "
        "integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe OF "
        "string:\n"
        "\t\tMATCH SELF.pop():\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\t\tRETURN Some(\"shared\")\n"
        "\t\t\t  END\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tRETURN None\n"
        "\t\t\t  END\n"
        "\t\t  END\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Iterator OF string FOR Map OF K "
        "TO V WHERE K: Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Map OF K "
        "TO V) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\t\tIF len(SELF) EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\t  END\n"
        "\t\tSELF.clear()\n"
        "\t\tRETURN Some(\"map once\")\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT Map\n"
        "IMPLEMENT Iterator OF integer FOR Set OF integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Set OF "
        "integer) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tIF len(SELF) EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\t  END\n"
        "\t\tIMMUTABLE VALUE VARIABLE first: integer = "
        "SELF.elements() AT 0\n"
        "\t\tSELF.remove(first)\n"
        "\t\tRETURN Some(first + 100)\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT Set\n"
        "PRIVATE GENERIC FUNCTION total(IMMUTABLE VALUE "
        "value: T) WHERE T: Iterator OF string RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE it: T = value\n"
        "\tRETURN it.count()\n"
        "END FUNCTION total\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tprint(xs.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE "
        "s: string) RETURNS IMMUTABLE VALUE string THEN "
        "s).collect() AT 0)\n"
        "\tprint(len(xs))\n"
        "\tprint(xs.take(1).count())\n"
        "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
        "integer = ARRAY 1, 2 END AS SHARED ARRAY OF "
        "integer\n"
        "\tIMMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF "
        "integer = ys\n"
        "\tprint(ys.filter(ANONYMOUS FUNCTION (IMMUTABLE "
        "VALUE s: string) RETURNS IMMUTABLE VALUE boolean "
        "THEN TRUE).count())\n"
        "\tprint(len(alias))\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
        "integer = Map OF string TO integer { \"a\": 1, "
        "\"b\": 2 }\n"
        "\tprint(m.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE "
        "s: string) RETURNS IMMUTABLE VALUE string THEN "
        "s).collect() AT 0)\n"
        "\tprint(len(m))\n"
        "\tMUTABLE VALUE VARIABLE st: Set OF integer = Set "
        "OF integer { 3, 1 }\n"
        "\tprint(st.sum())\n"
        "\tprint(len(st))\n"
        "\tIMMUTABLE VALUE VARIABLE words: ARRAY OF string "
        "= ARRAY \"x\", \"y\" END\n"
        "\tprint(words.zip(xs).collect() AT 0.second)\n"
        "\tprint(total OF (ARRAY OF integer)(xs))\n"
        "\tIMMUTABLE VALUE VARIABLE flags: ARRAY OF boolean "
        "= ARRAY TRUE, FALSE END\n"
        "\tprint(flags.count())\n"
        "\tMUTABLE VALUE VARIABLE zs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tzs.push(2)\n"
        "\tprint(len(zs))\n"
        "END FUNCTION main\n",
        "bare\n2\n1\n2\n0\nmap once\n2\n204\n2\nbare\n2\n2\n2\n");

    /* Inherent container implements dispatch by exact
       receiver pattern: generic bare and SHARED ARRAY,
       Map, and Set patterns bind their parameters from
       the receiver, a concrete pattern coexists with a
       generic one under a different method name, an alias
       and nested and repeated-parameter patterns match
       exactly, a generic method takes implement-first
       type arguments, mutable SELF writes back to a bare
       binding and through a SHARED shell, and overload
       sets resolve per exact form. Resolution order is
       inherent, then trait, then core. */
    expect_both_modes(
        "FROM std IMPORT typing\n"
        "PRIVATE TYPE Ints = SHARED ARRAY OF integer\n"
        "GENERIC IMPLEMENT ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY "
        "OF T) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 100\n"
        "\t  END FUNCTION tag\n"
        "\tPUBLIC GENERIC FUNCTION peek(IMMUTABLE VALUE "
        "SELF: ARRAY OF T, IMMUTABLE VALUE fallback: U) "
        "WHERE U: typing::AnyType RETURNS IMMUTABLE VALUE "
        "U:\n"
        "\t\tRETURN fallback\n"
        "\t  END FUNCTION peek\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT SHARED ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF T) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 200\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Map OF K TO V WHERE K: Hash, V: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: Map OF "
        "K TO V) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 300\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT Map\n"
        "GENERIC IMPLEMENT SHARED Set OF T WHERE T: Hash:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: SHARED "
        "Set OF T) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 400\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT Set\n"
        "IMPLEMENT Ints:\n"
        "\tPUBLIC FUNCTION alias_tag(IMMUTABLE VALUE SELF: "
        "Ints) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 500\n"
        "\t  END FUNCTION alias_tag\n"
        "END IMPLEMENT Ints\n"
        "GENERIC IMPLEMENT ARRAY OF (SHARED ARRAY OF T) "
        "WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION nested_tag(IMMUTABLE VALUE SELF: "
        "ARRAY OF (SHARED ARRAY OF T)) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tRETURN len(SELF) + 600\n"
        "\t  END FUNCTION nested_tag\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT Map OF T TO T WHERE T: Hash:\n"
        "\tPUBLIC FUNCTION pair_tag(IMMUTABLE VALUE SELF: "
        "Map OF T TO T) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 700\n"
        "\t  END FUNCTION pair_tag\n"
        "END IMPLEMENT Map\n"
        "IMPLEMENT ARRAY OF string:\n"
        "\tPUBLIC FUNCTION shout(IMMUTABLE VALUE SELF: ARRAY "
        "OF string) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF AT 0\n"
        "\t  END FUNCTION shout\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tprint(xs.tag())\n"
        "\tprint(xs.peek OF integer AND string(\"fb\"))\n"
        "\tMUTABLE VALUE VARIABLE ys: Ints = ARRAY 1 END AS "
        "SHARED ARRAY OF integer\n"
        "\tprint(ys.tag())\n"
        "\tprint(ys.alias_tag())\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
        "integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tprint(m.tag())\n"
        "\tMUTABLE VALUE VARIABLE st: SHARED Set OF integer "
        "= Set OF integer { 1, 2 } AS SHARED Set OF "
        "integer\n"
        "\tprint(st.tag())\n"
        "\tIMMUTABLE VALUE VARIABLE nested: ARRAY OF "
        "(SHARED ARRAY OF integer) = ARRAY ys END\n"
        "\tprint(nested.nested_tag())\n"
        "\tIMMUTABLE VALUE VARIABLE pairs: Map OF string TO "
        "string = Map OF string TO string { \"a\": \"b\" }\n"
        "\tprint(pairs.pair_tag())\n"
        "\tIMMUTABLE VALUE VARIABLE words: ARRAY OF string "
        "= ARRAY \"hi\" END\n"
        "\tprint(words.shout())\n"
        "\tprint(words.tag())\n"
        "END FUNCTION main\n",
        "102\nfb\n201\n501\n301\n402\n601\n701\nhi\n101\n");

    /* Inherent precedence and overloads: an inherent
       method wins over a trait method and over a core
       method of the same name, an inherent next wins the
       direct call while adapters and FOR still dispatch
       the Iterator implement, and overload sets on the
       bare and SHARED forms resolve independently. */
    expect_both_modes(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"trait\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Iterator OF string FOR ARRAY OF "
        "integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE Maybe OF "
        "string:\n"
        "\t\tIF len(SELF) EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\t  END\n"
        "\t\tSELF.clear()\n"
        "\t\tRETURN Some(\"iterator\")\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION render(IMMUTABLE VALUE "
        "SELF: ARRAY OF T, IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + value\n"
        "\t  END FUNCTION render\n"
        "\tPUBLIC OVERLOAD FUNCTION render(IMMUTABLE VALUE "
        "SELF: ARRAY OF T, IMMUTABLE VALUE value: string) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 100\n"
        "\t  END FUNCTION render\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT SHARED ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION render(IMMUTABLE VALUE "
        "SELF: SHARED ARRAY OF T, IMMUTABLE VALUE value: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + value + 1000\n"
        "\t  END FUNCTION render\n"
        "\tPUBLIC OVERLOAD FUNCTION render(IMMUTABLE VALUE "
        "SELF: SHARED ARRAY OF T, IMMUTABLE VALUE value: "
        "string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 1100\n"
        "\t  END FUNCTION render\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"inherent\"\n"
        "\t  END FUNCTION show\n"
        "\tPUBLIC FUNCTION next(IMMUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"inherent next\"\n"
        "\t  END FUNCTION next\n"
        "\tPUBLIC FUNCTION push(MUTABLE VALUE SELF: ARRAY "
        "OF integer, IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF) + 1000 + value\n"
        "\t  END FUNCTION push\n"
        "\tPUBLIC FUNCTION grow(MUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF AT 0 + 1 TO SELF AT 0\n"
        "\t\tRETURN SELF AT 0\n"
        "\t  END FUNCTION grow\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION grow(MUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tBIND SELF AT 0 + 10 TO SELF AT 0\n"
        "\t\tRETURN SELF AT 0 + 100\n"
        "\t  END FUNCTION grow\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tprint(xs.show())\n"
        "\tprint(xs.next())\n"
        "\tprint(xs.count())\n"
        "\tprint(len(xs))\n"
        "\tprint(xs.push(9))\n"
        "\tprint(len(xs))\n"
        "\tprint(xs.grow())\n"
        "\tprint(xs AT 0)\n"
        "\tprint(xs.render(5))\n"
        "\tprint(xs.render(\"x\"))\n"
        "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
        "integer = ARRAY 1, 2 END AS SHARED ARRAY OF "
        "integer\n"
        "\tIMMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF "
        "integer = ys\n"
        "\tprint(ys.grow())\n"
        "\tprint(alias AT 0)\n"
        "\tprint(ys.render(5))\n"
        "\tprint(ys.render(\"x\"))\n"
        "\tFOR IMMUTABLE VALUE s: string IN xs:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(xs))\n"
        "END FUNCTION main\n",
        "inherent\ninherent next\n1\n2\n1011\n2\n2\n2\n7\n102\n111\n11\n1007\n1102\n"
        "iterator\n0\n");

    /* Inherent container errors are plain: overlapping
       plain patterns in one form are one method declared
       twice, a missing form has no fallback, an implement
       bound is checked at the call, a plain method
       overlapping an overload set must carry the marker,
       and a static method is class syntax, not implement
       syntax. */
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "GENERIC IMPLEMENT ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY "
        "OF T) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 2\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "method 'tag' is already declared for type ARRAY OF "
        "integer");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "GENERIC IMPLEMENT ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY "
        "OF T) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT ARRAY OF U WHERE U: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY "
        "OF U) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 2\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "method 'tag' is already declared");
    expect_plain_error(
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tprint(ys.tag())\n"
        "END FUNCTION main\n",
        "type SHARED ARRAY OF integer has no method 'tag'");
    expect_plain_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "GENERIC IMPLEMENT ARRAY OF T WHERE T: Show:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY "
        "OF T) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(SELF)\n"
        "\t  END FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tprint(xs.tag())\n"
        "END FUNCTION main\n",
        "does not satisfy bound Show");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "GENERIC IMPLEMENT ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION render(IMMUTABLE VALUE "
        "SELF: ARRAY OF T, IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN value\n"
        "\t  END FUNCTION render\n"
        "\tPUBLIC OVERLOAD FUNCTION render(IMMUTABLE VALUE "
        "SELF: ARRAY OF T, IMMUTABLE VALUE value: string) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 2\n"
        "\t  END FUNCTION render\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION render(IMMUTABLE VALUE SELF: "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tRETURN 3\n"
        "\t  END FUNCTION render\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "shares its name with an overload set");
    expect_plain_error(
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC STATIC FUNCTION make() RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\t  END FUNCTION make\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "an implement block may contain only function "
        "declarations");

    /* Reflection over a dynamic container dispatches the
       exact form the value was converted from: type_name
       reports the bare or SHARED concrete type, call_dynamic
       runs that form's implement, and a mutable SELF method
       writes back into the dynamic value without touching
       the bare source binding, while the SHARED source
       alias observes the growth. */
    expect_both_modes(
        "FROM std IMPORT json\n"
        "FROM std IMPORT reflect\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE TRAIT Grow:\n"
        "\tPUBLIC FUNCTION grow(MUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Grow\n"
        "IMPLEMENT Grow FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION grow(MUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tSELF.push(1)\n"
        "\t\tRETURN len(SELF)\n"
        "\t  END FUNCTION grow\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Grow FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION grow(MUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tSELF.push(100)\n"
        "\t\tRETURN len(SELF) + 100\n"
        "\t  END FUNCTION grow\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
        "integer = xs AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE dyn_bare: SHARED DYNAMIC "
        "Show = xs AS SHARED DYNAMIC Show\n"
        "\tIMMUTABLE VALUE VARIABLE dyn_shared: SHARED "
        "DYNAMIC Show = ys AS SHARED DYNAMIC Show\n"
        "\tprint(reflect::type_name OF (SHARED DYNAMIC "
        "Show)(dyn_bare))\n"
        "\tprint(reflect::type_name OF (SHARED DYNAMIC "
        "Show)(dyn_shared))\n"
        "\tMATCH reflect::call_dynamic OF (SHARED DYNAMIC "
        "Show)(dyn_bare, \"show\", ARRAY END):\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(json::stringify(value))\n"
        "\t\t  END\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\t  END\n"
        "\t  END\n"
        "\tMATCH reflect::call_dynamic OF (SHARED DYNAMIC "
        "Show)(dyn_shared, \"show\", ARRAY END):\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(json::stringify(value))\n"
        "\t\t  END\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\t  END\n"
        "\t  END\n"
        "\tMUTABLE VALUE VARIABLE grow_bare: SHARED DYNAMIC "
        "Grow = xs AS SHARED DYNAMIC Grow\n"
        "\tMUTABLE VALUE VARIABLE grow_shared: SHARED "
        "DYNAMIC Grow = ys AS SHARED DYNAMIC Grow\n"
        "\tMATCH reflect::call_dynamic OF (SHARED DYNAMIC "
        "Grow)(grow_bare, \"grow\", ARRAY END):\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(json::stringify(value))\n"
        "\t\t  END\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\t  END\n"
        "\t  END\n"
        "\tprint(len(xs))\n"
        "\tMATCH reflect::call_dynamic OF (SHARED DYNAMIC "
        "Grow)(grow_shared, \"grow\", ARRAY END):\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(json::stringify(value))\n"
        "\t\t  END\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\t  END\n"
        "\t  END\n"
        "\tprint(len(ys))\n"
        "END FUNCTION main\n",
        "ARRAY OF integer\nSHARED ARRAY OF integer\n"
        "\"bare\"\n\"shared\"\n3\n2\n103\n3\n");

    /* Concrete receivers with different element types
       coexist; only overlapping patterns duplicate. */
    expect_both_modes(
        with_show_head(
            "IMPLEMENT Show FOR ARRAY OF integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
            "OF integer) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN \"ints\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "IMPLEMENT Show FOR ARRAY OF string:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
            "OF string) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN \"strings\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "IMPLEMENT Show FOR Map OF string TO integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF "
            "string TO integer) RETURNS IMMUTABLE VALUE "
            "string:\n"
            "\t\tRETURN \"map a\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT Map\n"
            "IMPLEMENT Show FOR Map OF integer TO string:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF "
            "integer TO string) RETURNS IMMUTABLE VALUE "
            "string:\n"
            "\t\tRETURN \"map b\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT Map\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint((ARRAY 1 END).show())\n"
            "\tprint((ARRAY \"a\" END).show())\n"
            "\tIMMUTABLE VALUE VARIABLE a: Map OF string TO "
            "integer = Map OF string TO integer { \"a\": 1 }\n"
            "\tIMMUTABLE VALUE VARIABLE b: Map OF integer TO "
            "string = Map OF integer TO string { 1: \"a\" }\n"
            "\tprint(a.show())\n"
            "\tprint(b.show())\n"
            "END FUNCTION main\n"),
        "ints\nstrings\nmap a\nmap b\n");

    /* Missing exact form: no fallback in either direction
       for a call, a bound, dynamic conversion, or a
       supertrait. */
    expect_plain_error(
        with_show_head(
            "IMPLEMENT Show FOR ARRAY OF integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
            "OF integer) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN \"bare\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
            "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
            "\tprint(ys.show())\n"
            "END FUNCTION main\n"),
        "type SHARED ARRAY OF integer has no method 'show'");
    expect_plain_error(
        with_show_head(
            "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: "
            "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE "
            "string:\n"
            "\t\tRETURN \"shared\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
            "ARRAY 1 END\n"
            "\tprint(xs.show())\n"
            "END FUNCTION main\n"),
        "type ARRAY OF integer has no method 'show'");
    expect_plain_error(
        with_show_head(
            "IMPLEMENT Show FOR ARRAY OF integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
            "OF integer) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN \"bare\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "PRIVATE GENERIC FUNCTION describe(IMMUTABLE VALUE "
            "value: T) WHERE T: Show RETURNS IMMUTABLE VALUE "
            "string:\n"
            "\tRETURN value.show()\n"
            "END FUNCTION describe\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE ys: SHARED ARRAY OF "
            "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
            "\tprint(describe OF (SHARED ARRAY OF integer)(ys))\n"
            "END FUNCTION main\n"),
        "SHARED ARRAY OF integer does not satisfy bound Show");
    expect_plain_error(
        with_show_head(
            "IMPLEMENT Show FOR SHARED Map OF string TO "
            "integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: "
            "SHARED Map OF string TO integer) RETURNS IMMUTABLE "
            "VALUE string:\n"
            "\t\tRETURN \"shared\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT Map\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer { \"a\": 1 }\n"
            "\tIMMUTABLE VALUE VARIABLE dyn: SHARED DYNAMIC "
            "Show = m AS SHARED DYNAMIC Show\n"
            "\tprint(dyn.show())\n"
            "END FUNCTION main\n"),
        "type Map OF string TO integer does not implement "
        "trait Show");
    expect_plain_error(
        "PRIVATE TRAIT Label:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Label\n"
        "PRIVATE TRAIT Named: Label:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "IMPLEMENT Label FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION label(IMMUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare\"\n"
        "\t  END FUNCTION label\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Named FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"named\"\n"
        "\t  END FUNCTION name\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "SHARED ARRAY OF integer");

    /* Duplicate same form, generic overlap, repeated
       parameter overlap, and Convert duplicate in one form. */
    expect_plain_error(
        with_show_head(
            "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: "
            "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE "
            "string:\n"
            "\t\tRETURN \"one\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: "
            "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE "
            "string:\n"
            "\t\tRETURN \"two\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n"),
        "duplicate implement of trait 'Show' for type SHARED "
        "ARRAY OF integer");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "GENERIC IMPLEMENT Show FOR ARRAY OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF "
        "T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"generic\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"concrete\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'Show' for type ARRAY "
        "OF integer");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "GENERIC IMPLEMENT Show FOR Map OF T TO T WHERE T: "
        "Hash:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF T "
        "TO T) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"generic\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT Map\n"
        "IMPLEMENT Show FOR Map OF integer TO integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF "
        "integer TO integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"concrete\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT Map\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'Show' for type Map OF "
        "integer TO integer");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "IMPLEMENT typing::Convert OF string FOR SHARED ARRAY "
        "OF integer:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: "
        "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE "
        "string:\n"
        "\t\tRETURN \"one\"\n"
        "\t  END FUNCTION convert\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT typing::Convert OF string FOR SHARED ARRAY "
        "OF integer:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: "
        "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE "
        "string:\n"
        "\t\tRETURN \"two\"\n"
        "\t  END FUNCTION convert\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'typing::Convert' for "
        "type SHARED ARRAY OF integer");

    /* Receiver form errors are plain and name the form. */
    expect_plain_error(
        with_show_head(
            "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
            "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY "
            "OF integer) RETURNS IMMUTABLE VALUE string:\n"
            "\t\tRETURN \"wrong\"\n"
            "\t  END FUNCTION show\n"
            "END IMPLEMENT ARRAY\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n"),
        "must be SHARED ARRAY OF integer, found ARRAY OF "
        "integer");
    expect_plain_error(
        "IMPLEMENT integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: integer) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"inherent\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT integer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "inherent implement receiver must be a structure, "
        "enumeration, ARRAY, Map, or Set type, found integer");
    expect_plain_error(
        "IMPLEMENT Add FOR integer:\n"
        "\tPUBLIC FUNCTION add(IMMUTABLE VALUE SELF: integer, "
        "IMMUTABLE VALUE other: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tRETURN SELF + other\n"
        "\t  END FUNCTION add\n"
        "END IMPLEMENT integer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "trait implement receiver must be a structure, "
        "enumeration, ARRAY, Map, or Set type, found integer");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "GENERIC IMPLEMENT Show FOR ARRAY OF integer WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"phantom\"\n"
        "\t  END FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not occur in receiver ARRAY OF integer");

    /* FOREIGN: every container and dynamic form is a plain
       checker error at the declaration, in expanded exact
       form, however it reaches the boundary. */
    {
        static const struct {
            const char *source;
            const char *needle;
        } cases[] = {
            {"PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: SHARED ARRAY OF integer) RETURNS IMMUTABLE "
             "VALUE integer FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "foreign parameter 'x' has type SHARED ARRAY OF "
             "integer, which has no C ABI mapping"},
            {"PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: integer) RETURNS IMMUTABLE VALUE SHARED Map OF "
             "string TO integer FROM LIBRARY \"c\" SYMBOL "
             "\"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "returns SHARED Map OF string TO integer, which "
             "has no C ABI mapping"},
            {"PRIVATE TRAIT Show:\n"
             "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: "
             "SELF) RETURNS IMMUTABLE VALUE string\n"
             "END TRAIT Show\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: SHARED DYNAMIC Show) RETURNS IMMUTABLE VALUE "
             "integer FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "foreign parameter 'x' has type SHARED DYNAMIC "
             "Show, which has no C ABI mapping"},
            {"PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: ARRAY OF integer) RETURNS IMMUTABLE VALUE "
             "integer FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "foreign parameter 'x' has type ARRAY OF "
             "integer, which has no C ABI mapping"},
            {"PRIVATE TYPE Ints = SHARED ARRAY OF integer\n"
             "PRIVATE TYPE MoreInts = Ints\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: MoreInts) RETURNS IMMUTABLE VALUE integer FROM "
             "LIBRARY \"c\" SYMBOL \"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "foreign parameter 'x' has type SHARED ARRAY OF "
             "integer, which has no C ABI mapping"},
            {"PRIVATE TYPE Ints = SHARED Set OF integer\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: integer) RETURNS IMMUTABLE VALUE Ints FROM "
             "LIBRARY \"c\" SYMBOL \"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "returns SHARED Set OF integer, which has no C "
             "ABI mapping"},
            {"PRIVATE TYPE Callback = Function(IMMUTABLE VALUE "
             "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE "
             "integer\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "cb: Callback) RETURNS IMMUTABLE VALUE integer "
             "FROM LIBRARY \"c\" SYMBOL \"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "SHARED ARRAY OF integer"},
            {"PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "cb: Function(IMMUTABLE VALUE integer) RETURNS "
             "IMMUTABLE VALUE SHARED DYNAMIC Show) RETURNS "
             "IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL "
             "\"labs\"\n"
             "PRIVATE TRAIT Show:\n"
             "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: "
             "SELF) RETURNS IMMUTABLE VALUE string\n"
             "END TRAIT Show\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "SHARED DYNAMIC Show"},
            {"PRIVATE TYPE Ints = SHARED ARRAY OF integer\n"
             "ANNOTATIONS\n\tREPRESENTATION(C)\nEND\n"
             "PRIVATE STRUCTURE Holder:\n"
             "\tPUBLIC MUTABLE VALUE FIELD xs: Ints\n"
             "END STRUCTURE Holder\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: Holder) RETURNS IMMUTABLE VALUE integer FROM "
             "LIBRARY \"c\" SYMBOL \"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "field 'xs' of structure 'Holder' has type "
             "SHARED ARRAY OF integer"},
            {"FROM std IMPORT typing\n"
             "ANNOTATIONS\n\tREPRESENTATION(C)\nEND\n"
             "PRIVATE GENERIC STRUCTURE Wrapper WHERE T: "
             "typing::AnyType:\n"
             "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
             "END STRUCTURE Wrapper\n"
             "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE "
             "x: Wrapper OF (SHARED ARRAY OF integer)) RETURNS "
             "IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL "
             "\"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "SHARED ARRAY OF integer"},
            {"PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE "
             "REFERENCE x: SHARED ARRAY OF integer) RETURNS "
             "IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL "
             "\"labs\"\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n\tprint(1)\nEND FUNCTION main\n",
             "SHARED ARRAY OF integer"},
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            expect_plain_error(cases[i].source, cases[i].needle);
        }
    }
    /* A SHARED container in a variadic tail is rejected at
       the call in its exact form. */
    expect_plain_error(
        "FROM std IMPORT ffi\n"
        "PRIVATE UNSAFE FOREIGN FUNCTION c_sprintf(IMMUTABLE "
        "VALUE buf: pointer, IMMUTABLE VALUE fmt: string, ...) "
        "RETURNS IMMUTABLE VALUE i32 FROM LIBRARY \"c\" SYMBOL "
        "\"sprintf\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE buf: pointer = UNSAFE "
        "ffi::alloc(64)\n"
        "\tIMMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tprint(UNSAFE c_sprintf(buf, \"%d\", xs))\n"
        "END FUNCTION main\n",
        "SHARED ARRAY OF integer");

    check_compiled_c_helper();
}
