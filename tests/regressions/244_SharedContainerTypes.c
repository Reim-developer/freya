#include <stdio.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: container sharing was hidden magic. Assignment
   aliased every container, array methods wrote back so an
   alias missed push, element BIND wrote through so an alias
   saw it, and map and set mutation was always in place.
   Sharing is now written in the type: bare ARRAY, Map, and
   Set are value containers whose mutation is never
   observable through another binding, and SHARED ARRAY,
   SHARED Map, SHARED Set, and SHARED DYNAMIC alias one
   shell whose every mutation is visible through every
   alias. Conversion between forms is explicit through AS,
   clone(), and share(). The teeth are behavior in the VM
   and the JIT: reverting copy-on-write element writes or
   shared in-place push changes the printed lengths. */

static void expect_both_modes(const char *source, const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

static void expect_plain_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    /* No migration hint for the removed spellings. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write 'SHARED"));
}

/* Split so no string literal exceeds the ISO C99
   minimum length compilers are required to support. */
static const char *sharing_program_first =
        "FROM std IMPORT typing\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD shared_items: SHARED ARRAY OF integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE ENUMERATION Box:\n"
        "\tItems(SHARED ARRAY OF integer)\n"
        "\tEmpty\n"
        "END ENUMERATION Box\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE OVERLOAD FUNCTION form(IMMUTABLE VALUE value: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"bare\"\n"
        "END FUNCTION form\n"
        "PRIVATE OVERLOAD FUNCTION form(IMMUTABLE VALUE value: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"shared\"\n"
        "END FUNCTION form\n"
        "PRIVATE FUNCTION bump_shared(IMMUTABLE VALUE value: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE SHARED ARRAY OF integer:\n"
        "\tvalue.push(7)\n"
        "\tRETURN value\n"
        "END FUNCTION bump_shared\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE bare: ARRAY OF integer = ARRAY 3, 1, 2 END\n"
        "\tIMMUTABLE VALUE VARIABLE bare_alias: ARRAY OF integer = bare\n"
        "\tBIND 99 TO bare AT 0\n"
        "\tbare.push(4)\n"
        "\tprint(bare_alias AT 0)\n"
        "\tprint(len(bare_alias))\n"
        "\tprint(bare.pop().value_or(0))\n"
        "\tbare.insert(0, 8)\n"
        "\tprint(bare.remove(0).value_or(0))\n"
        "\tbare.sort()\n"
        "\tprint(bare AT 0)\n"
        "\tbare.reverse()\n"
        "\tprint(bare AT 0)\n"
        "\tprint(len(bare_alias))\n"
        "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF integer = ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF integer = shared\n"
        "\tBIND 99 TO shared AT 0\n"
        "\tshared.push(4)\n"
        "\tprint(shared_alias AT 0)\n"
        "\tprint(len(shared_alias))\n"
        "\tprint(shared.pop().value_or(0))\n"
        "\tshared.insert(0, 8)\n"
        "\tprint(shared_alias AT 0)\n"
        "\tprint(shared.remove(0).value_or(0))\n"
        "\tshared.sort()\n"
        "\tprint(shared_alias AT 0)\n"
        "\tshared.reverse()\n"
        "\tprint(shared_alias AT 0)\n"
        "\tMUTABLE VALUE VARIABLE bare_map: Map OF string TO integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tIMMUTABLE VALUE VARIABLE bare_map_alias: Map OF string TO integer = bare_map\n"
        "\tbare_map.insert(\"b\", 2)\n"
        "\tprint(len(bare_map_alias))\n"
        "\tbare_map.remove(\"a\")\n"
        "\tprint(len(bare_map))\n"
        "\tbare_map.clear()\n"
        "\tprint(len(bare_map))\n"
        "\tprint(len(bare_map_alias))\n"
        "\tMUTABLE VALUE VARIABLE shared_map: SHARED Map OF string TO integer = bare_map_alias AS SHARED Map OF string TO integer\n"
        "\tIMMUTABLE VALUE VARIABLE shared_map_alias: SHARED Map OF string TO integer = shared_map\n"
        "\tshared_map.insert(\"b\", 2)\n"
        "\tprint(len(shared_map_alias))\n"
        "\tshared_map.remove(\"a\")\n"
;
static const char *sharing_program_second =
        "\tprint(len(shared_map_alias))\n"
        "\tshared_map.clear()\n"
        "\tprint(len(shared_map_alias))\n"
        "\tMUTABLE VALUE VARIABLE bare_set: Set OF integer = Set OF integer { 1, 2 }\n"
        "\tIMMUTABLE VALUE VARIABLE bare_set_alias: Set OF integer = bare_set\n"
        "\tbare_set.add(3)\n"
        "\tprint(len(bare_set_alias))\n"
        "\tbare_set.remove(1)\n"
        "\tprint(len(bare_set))\n"
        "\tbare_set.clear()\n"
        "\tprint(len(bare_set_alias))\n"
        "\tMUTABLE VALUE VARIABLE shared_set: SHARED Set OF integer = bare_set_alias.share()\n"
        "\tIMMUTABLE VALUE VARIABLE shared_set_alias: SHARED Set OF integer = shared_set\n"
        "\tshared_set.add(3)\n"
        "\tprint(len(shared_set_alias))\n"
        "\tshared_set.remove(1)\n"
        "\tprint(len(shared_set_alias))\n"
        "\tshared_set.clear()\n"
        "\tprint(len(shared_set_alias))\n"
        "\tMUTABLE VALUE VARIABLE converted: ARRAY OF integer = shared AS ARRAY OF integer\n"
        "\tconverted.push(5)\n"
        "\tprint(len(shared))\n"
        "\tMUTABLE VALUE VARIABLE cloned: ARRAY OF integer = shared.clone()\n"
        "\tcloned.push(6)\n"
        "\tprint(len(shared))\n"
        "\tprint(form(bare))\n"
        "\tprint(form(shared))\n"
        "\tIMMUTABLE VALUE VARIABLE generic_shared: SHARED ARRAY OF integer = identity OF (SHARED ARRAY OF integer)(shared)\n"
        "\tgeneric_shared.push(11)\n"
        "\tprint(len(shared))\n"
        "\tIMMUTABLE VALUE VARIABLE returned: SHARED ARRAY OF integer = bump_shared(shared)\n"
        "\tprint(len(returned))\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(items: ARRAY 1 END, shared_items: shared)\n"
        "\tIMMUTABLE VALUE VARIABLE holder_copy: Holder = holder\n"
        "\tholder.items.push(2)\n"
        "\tholder.shared_items.push(12)\n"
        "\tprint(len(holder_copy.items))\n"
        "\tprint(len(holder_copy.shared_items))\n"
        "\tMUTABLE VALUE VARIABLE nested: ARRAY OF (SHARED ARRAY OF integer) = ARRAY shared END\n"
        "\tIMMUTABLE VALUE VARIABLE nested_copy: ARRAY OF (SHARED ARRAY OF integer) = nested\n"
        "\t(nested AT 0).push(13)\n"
        "\tprint(len(nested_copy AT 0))\n"
        "\tMUTABLE VALUE VARIABLE outer: SHARED ARRAY OF (ARRAY OF integer) = ARRAY ARRAY 1 END END AS SHARED ARRAY OF (ARRAY OF integer)\n"
        "\tIMMUTABLE VALUE VARIABLE outer_alias: SHARED ARRAY OF (ARRAY OF integer) = outer\n"
        "\tMUTABLE VALUE VARIABLE inner: ARRAY OF integer = outer AT 0\n"
        "\tinner.push(2)\n"
        "\tprint(len(outer_alias AT 0))\n"
        "\tBIND 9 TO (outer AT 0) AT 0\n"
        "\tprint((outer_alias AT 0) AT 0)\n"
        "\tMUTABLE VALUE VARIABLE boxed: Box = Box::Items(shared)\n"
        "\tMATCH boxed:\n"
        "\t\tCASE Items(MUTABLE VALUE items):\n"
        "\t\t\titems.push(14)\n"
        "\t\tEND\n"
        "\t\tCASE Empty:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(len(shared))\n"
        "\tprint(bare EQUAL ARRAY 99, 2, 1 END)\n"
        "\tprint(shared EQUAL shared.clone())\n"
        "\tprint(bare NOT EQUAL shared)\n"
        "\tIMMUTABLE VALUE VARIABLE callback: Function(IMMUTABLE VALUE SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE SHARED ARRAY OF integer = bump_shared\n"
        "\tprint(len(callback(shared)))\n"
        "\tIMMUTABLE VALUE VARIABLE empty_shared: SHARED ARRAY OF integer = ARRAY END AS SHARED ARRAY OF integer\n"
        "\tempty_shared.push(1)\n"
        "\tprint(len(empty_shared))\n"
        "END FUNCTION main\n"
;

void test_regression_244_shared_container_types(void) {
    char sharing_program[8192];
    snprintf(sharing_program, sizeof sharing_program, "%s%s",
             sharing_program_first, sharing_program_second);
    expect_both_modes(
        sharing_program,
        "3\n"
        "3\n"
        "4\n"
        "8\n"
        "1\n"
        "99\n"
        "3\n"
        "99\n"
        "4\n"
        "4\n"
        "8\n"
        "8\n"
        "1\n"
        "99\n"
        "1\n"
        "1\n"
        "0\n"
        "1\n"
        "2\n"
        "1\n"
        "0\n"
        "2\n"
        "2\n"
        "2\n"
        "3\n"
        "2\n"
        "0\n"
        "3\n"
        "3\n"
        "bare\n"
        "shared\n"
        "4\n"
        "5\n"
        "1\n"
        "6\n"
        "7\n"
        "1\n"
        "9\n"
        "8\n"
        "true\n"
        "true\n"
        "true\n"
        "9\n"
        "1\n"
    );

    /* Iterator snapshot against shared observation, dynamic
       alias mutation, a cycle through a SHARED Map compared
       coinductively, and channel transfer preserving the
       sharing graph while cutting sender identity. */
    expect_both_modes(
        "PRIVATE TRAIT Counter:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE integer\n"
        "END TRAIT Counter\n"
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Box\n"
        "IMPLEMENT Counter FOR Box:\n"
        "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Box) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION bump\n"
        "END IMPLEMENT Box\n"
        "PRIVATE ENUMERATION Node:\n"
        "\tLeaf\n"
        "\tBranch(SHARED Map OF string TO Node)\n"
        "END ENUMERATION Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE bare: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tIMMUTABLE VALUE VARIABLE bare_iter: Iterator OF integer = bare.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\tBIND 99 TO bare AT 0\n"
        "\tbare.push(4)\n"
        "\tprint(bare_iter.sum())\n"
        "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF integer = ARRAY 1, 2, 3 END AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE shared_iter: Iterator OF integer = shared.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x)\n"
        "\tBIND 99 TO shared AT 0\n"
        "\tshared.push(4)\n"
        "\tprint(shared_iter.sum())\n"
        "\tMUTABLE VALUE VARIABLE counter: SHARED DYNAMIC Counter = NEW Box(value: 1) AS SHARED DYNAMIC Counter\n"
        "\tMUTABLE VALUE VARIABLE counter_alias: SHARED DYNAMIC Counter = counter\n"
        "\tprint(counter.bump())\n"
        "\tprint(counter_alias.bump())\n"
        "\tMUTABLE VALUE VARIABLE cycle: SHARED Map OF string TO Node = Map OF string TO Node { } AS SHARED Map OF string TO Node\n"
        "\tcycle.insert(\"self\", Node::Branch(cycle))\n"
        "\tMUTABLE VALUE VARIABLE cycle2: SHARED Map OF string TO Node = Map OF string TO Node { } AS SHARED Map OF string TO Node\n"
        "\tcycle2.insert(\"self\", Node::Branch(cycle2))\n"
        "\tprint(cycle EQUAL cycle2)\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF (SHARED ARRAY OF integer, SHARED ARRAY OF integer) = NEW Channel OF (SHARED ARRAY OF integer, SHARED ARRAY OF integer)(capacity: unbounded)\n"
        "\tch.send((shared, shared))\n"
        "\tshared.push(5)\n"
        "\tMATCH ch.recv():\n"
        "\t\tCASE Some(MUTABLE VALUE pair):\n"
        "\t\t\tprint(len(pair.0))\n"
        "\t\t\tpair.0.push(9)\n"
        "\t\t\tprint(len(pair.1))\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(len(shared))\n"
        "END FUNCTION main\n",
        "6\n"
        "104\n"
        "2\n"
        "3\n"
        "true\n"
        "4\n"
        "5\n"
        "5\n"
    );

    /* Plain errors: SHARED on a type with no shared form,
       bare DYNAMIC, implicit form mixing in both directions,
       a literal assigned to a SHARED annotation, and a
       redundant same-form AS. */
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: SHARED string = \"a\"\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "'SHARED' applies only to ARRAY, Map, Set, and DYNAMIC types");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: SHARED integer = 1\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "'SHARED' applies only to ARRAY, Map, Set, and DYNAMIC types");
    expect_plain_error(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: DYNAMIC Show = 1\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "'DYNAMIC' alone does not name a type");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: SHARED ARRAY OF integer = "
        "ARRAY 1 END\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "expected SHARED ARRAY OF integer, found ARRAY OF integer");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE s: SHARED ARRAY OF integer = "
        "ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE x: ARRAY OF integer = s\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "expected ARRAY OF integer, found SHARED ARRAY OF integer");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: ARRAY OF integer = "
        "ARRAY 1 END AS ARRAY OF integer\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "conversion from ARRAY OF integer to itself is redundant");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: SHARED Map OF string TO "
        "integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "expected SHARED Map OF string TO integer, found "
        "Map OF string TO integer");
    /* Containers are not hashable in either form. */
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: Map OF (SHARED ARRAY OF "
        "integer) TO integer = Map OF (SHARED ARRAY OF integer) "
        "TO integer { }\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "hash");
}
