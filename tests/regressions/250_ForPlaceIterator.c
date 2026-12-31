#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: FOR over an iterator stored in a place (a
   struct field, an array element, a map entry, a tuple
   element, or a nested path) copied the iterator into a
   hidden local and advanced only the copy, so the place
   never moved: a second loop restarted, BREAK and RETURN
   lost the advance, and the body read the stale state
   through the place. A named iterator advanced in place
   and a temporary was owned by the loop; the place form
   was the odd one out.

   A place iterator now reloads the place before each
   next call and stores the advanced iterator back into
   the same place right after it, before the loop
   variable binds and before the None exit, so every
   exit path (fallthrough, BREAK, CONTINUE, RETURN, and
   a body error unwinding through DEFER) observes each
   advance exactly once and no exit stores twice. The
   index and key operands evaluate once before the loop.
   Reloading observes a body mutation or replacement of
   the place on the next iteration, exactly as rebinding
   a named iterator does, and a nested loop over the same
   place resumes where the inner loop left it. The store
   walks the path copy-on-write, so a bare alias of the
   root, the array, or the map does not observe the
   advance, while a SHARED container iterator drains
   through its aliases. A reference field, a reference
   root, a captured root, and SELF name the same place
   the write-back lands in. The place must be mutable,
   exactly as for a mutable-self method receiver: an
   immutable root or field is a plain E0601 and an
   element that is not a place is E0602, while a
   temporary, a temporary-rooted place, and a named
   binding keep their previous behavior. An Iterator OF
   T adapter and a SHARED DYNAMIC iterator are shared
   cursors whose advance is already visible through the
   place, so they store nothing back; a dynamic place
   still requires mutability, as a named dynamic
   iterator does. Builtin array, map, string, and range
   iteration keep their snapshot semantics. The teeth
   are behavioral in the VM and the JIT: without the
   write-back every resumed loop below restarts and
   every place read returns its initial state. */

static void expect_both_modes(const char *source,
                              const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
}

static void expect_plain_error_code(const char *source, const char *needle,
                         const char *code) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, code), result.diagnostics);
    /* Plain errors only: no migration hint. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
}

static void expect_runtime_error(const char *source,
                                 const char *expected_output) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected_output, jit.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(jit.diagnostics, "division by zero"),
        jit.diagnostics);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected_output, vm.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(vm.diagnostics, "division by zero"),
        vm.diagnostics);
}

static const char *head =
    "PRIVATE STRUCTURE Counter:\n"
    "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD limit: integer\n"
    "END STRUCTURE Counter\n"
    "IMPLEMENT Iterator OF integer FOR Counter:\n"
    "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Counter) "
    "RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
    "\t\tIF SELF.current GREATER THAN OR EQUAL SELF.limit:\n"
    "\t\t\tRETURN None\n"
    "\t\t  END\n"
    "\t\tIMMUTABLE VALUE VARIABLE value: integer = "
    "SELF.current\n"
    "\t\tBIND SELF.current + 1 TO SELF.current\n"
    "\t\tRETURN Some(value)\n"
    "\t  END FUNCTION next\n"
    "END IMPLEMENT Counter\n"
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD counter: Counter\n"
    "END STRUCTURE Inner\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD counter: Counter\n"
    "\tPUBLIC MUTABLE VALUE FIELD counters: ARRAY OF Counter\n"
    "\tPUBLIC MUTABLE VALUE FIELD by_name: Map OF string "
    "TO Counter\n"
    "\tPUBLIC MUTABLE VALUE FIELD inner: Inner\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD frozen: Counter\n"
    "\tPUBLIC MUTABLE REFERENCE FIELD refcounter: Counter\n"
    "\tPUBLIC MUTABLE VALUE FIELD cursor: Iterator OF "
    "integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD frozen_cursor: "
    "Iterator OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD dyn: SHARED DYNAMIC "
    "Iterator OF integer\n"
    "\tPUBLIC IMMUTABLE VALUE FIELD frozen_dyn: SHARED "
    "DYNAMIC Iterator OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD values: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD table: Map OF string "
    "TO integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD text: string\n"
    "\tPUBLIC MUTABLE VALUE FIELD picks: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD keys: integer\n"
    "END STRUCTURE Holder\n"
    "IMPLEMENT Holder:\n"
    "\tPUBLIC FUNCTION drain(MUTABLE VALUE SELF: Holder) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\t\tFOR IMMUTABLE VALUE n: integer IN SELF.counter:\n"
    "\t\t\tBIND total + n TO total\n"
    "\t\t  END\n"
    "\t\tRETURN total\n"
    "\t  END FUNCTION drain\n"
    "\tPUBLIC FUNCTION pick(MUTABLE VALUE SELF: Holder) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tBIND SELF.picks + 1 TO SELF.picks\n"
    "\t\tRETURN 0\n"
    "\t  END FUNCTION pick\n"
    "\tPUBLIC FUNCTION key(MUTABLE VALUE SELF: Holder) "
    "RETURNS IMMUTABLE VALUE string:\n"
    "\t\tBIND SELF.keys + 1 TO SELF.keys\n"
    "\t\tRETURN \"a\"\n"
    "\t  END FUNCTION key\n"
    "END IMPLEMENT Holder\n"
    "PRIVATE FUNCTION make_holder() RETURNS IMMUTABLE "
    "VALUE Holder:\n"
    "\tMUTABLE VALUE VARIABLE base: Counter = NEW "
    "Counter(current: 100, limit: 103)\n"
    "\tRETURN NEW Holder(counter: NEW Counter(current: 0, "
    "limit: 3), counters: ARRAY NEW Counter(current: 10, "
    "limit: 12) END, by_name: Map OF string TO Counter "
    "{ \"a\": NEW Counter(current: 20, limit: 22) }, "
    "inner: NEW Inner(counter: NEW Counter(current: 30, "
    "limit: 32)), frozen: NEW Counter(current: 50, "
    "limit: 52), refcounter: base, cursor: ARRAY 1, 2, 3 "
    "END.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: "
    "integer) RETURNS IMMUTABLE VALUE integer THEN x * "
    "10), frozen_cursor: ARRAY 4, 5 END.map(ANONYMOUS "
    "FUNCTION (IMMUTABLE VALUE x: integer) RETURNS "
    "IMMUTABLE VALUE integer THEN x), dyn: NEW "
    "Counter(current: 7, limit: 9) AS SHARED DYNAMIC "
    "Iterator OF integer, frozen_dyn: NEW "
    "Counter(current: 60, limit: 62) AS SHARED DYNAMIC "
    "Iterator OF integer, values: ARRAY 1, 2, 3 END, "
    "table: Map OF string TO integer { \"a\": 1 }, "
    "text: \"ab\", picks: 0, keys: 0)\n"
    "END FUNCTION make_holder\n";

static char source_buffer[16384];

static const char *with_head(const char *body) {
    snprintf(source_buffer, sizeof source_buffer, "%s%s", head,
             body);
    return source_buffer;
}

static const char *main_body(const char *body) {
    snprintf(source_buffer, sizeof source_buffer,
             "%s"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
             "void:\n"
             "%s"
             "END FUNCTION main\n",
             head, body);
    return source_buffer;
}

void test_regression_250_for_place_iterator(void) {
    /* Field, array element, map entry, nested field, and
       tuple element places advance in place: the body
       reads the advanced state through the place, a bare
       alias copy does not observe it, BREAK resumes, and
       the index and key operands evaluate once. */
    expect_both_modes(
        main_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tIMMUTABLE VALUE VARIABLE alias: Holder = "
            "holder\n"
            "\tIMMUTABLE VALUE VARIABLE counters_alias: "
            "ARRAY OF Counter = holder.counters\n"
            "\tIMMUTABLE VALUE VARIABLE map_alias: Map OF "
            "string TO Counter = holder.by_name\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tprint(n)\n"
            "\t\tprint(holder.counter.current)\n"
            "\t  END\n"
            "\tprint(alias.counter.current)\n"
            "\tBIND NEW Counter(current: 0, limit: 5) TO "
            "holder.counter\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tprint(n)\n"
            "\t\tBREAK\n"
            "\t  END\n"
            "\tprint(holder.counter.current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tprint(n)\n"
            "\t\tIF n EQUAL 2:\n"
            "\t\t\tCONTINUE\n"
            "\t\t  END\n"
            "\t  END\n"
            "\tprint(holder.counter.current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counters AT (holder.pick()):\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint((holder.counters AT 0).current)\n"
            "\tprint((counters_alias AT 0).current)\n"
            "\tprint(holder.picks)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.by_name AT (holder.key()):\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint((holder.by_name AT \"a\").current)\n"
            "\tprint((map_alias AT \"a\").current)\n"
            "\tprint(holder.keys)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.inner.counter:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint(holder.inner.counter.current)\n"
            "\tMUTABLE VALUE VARIABLE pair: (Counter, "
            "integer) = (NEW Counter(current: 40, limit: "
            "42), 0)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN pair.0:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint(pair.0.current)\n"),
        "0\n1\n1\n2\n2\n3\n0\n0\n1\n1\n2\n3\n4\n5\n"
        "10\n11\n12\n10\n1\n20\n21\n22\n20\n1\n"
        "30\n31\n32\n40\n41\n42\n");

    /* A nested loop over the same place resumes where
       the inner loop left it, and a body mutation or
       replacement of the place is what the next
       iteration advances. */
    expect_both_modes(
        main_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tBIND NEW Counter(current: 0, limit: 4) TO "
            "holder.counter\n"
            "\tFOR IMMUTABLE VALUE outer: integer IN "
            "holder.counter:\n"
            "\t\tprint(outer)\n"
            "\t\tFOR IMMUTABLE VALUE inner: integer IN "
            "holder.counter:\n"
            "\t\t\tprint(inner)\n"
            "\t\t\tBREAK\n"
            "\t\t  END\n"
            "\t  END\n"
            "\tprint(holder.counter.current)\n"
            "\tBIND NEW Counter(current: 0, limit: 10) TO "
            "holder.counter\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tprint(n)\n"
            "\t\tIF n EQUAL 0:\n"
            "\t\t\tBIND 8 TO holder.counter.current\n"
            "\t\t  END\n"
            "\t  END\n"
            "\tBIND NEW Counter(current: 0, limit: 10) TO "
            "holder.counter\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tprint(n)\n"
            "\t\tIF n EQUAL 0:\n"
            "\t\t\tBIND NEW Counter(current: 20, limit: "
            "22) TO holder.counter\n"
            "\t\t  END\n"
            "\t  END\n"
            "\tprint(holder.counter.current)\n"),
        "0\n1\n2\n3\n4\n0\n8\n9\n0\n20\n21\n22\n");

    /* RETURN inside the loop, SELF as the root, a
       reference field, a reference root, and a captured
       root all write back to the one place. */
    expect_both_modes(
        with_head(
            "PRIVATE FUNCTION first_current(MUTABLE VALUE "
            "holder: Holder) RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tRETURN holder.counter.current\n"
            "\t  END\n"
            "\tRETURN -1\n"
            "END FUNCTION first_current\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tprint(first_current(holder))\n"
            "\tprint(holder.counter.current)\n"
            "\tprint(holder.drain())\n"
            "\tprint(holder.counter.current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.refcounter:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint(holder.refcounter.current)\n"
            "\tBIND NEW Counter(current: 0, limit: 2) TO "
            "holder.counter\n"
            "\tMUTABLE REFERENCE VARIABLE alias: Holder = "
            "holder\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "alias.counter:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint(holder.counter.current)\n"
            "\tBIND NEW Counter(current: 0, limit: 2) TO "
            "holder.counter\n"
            "\tIMMUTABLE VALUE VARIABLE run: Function() "
            "RETURNS IMMUTABLE VALUE integer = ANONYMOUS "
            "FUNCTION CAPTURE MUTABLE VALUE holder () "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\t\tprint(n)\n"
            "\t\t  END\n"
            "\t\tRETURN holder.counter.current\n"
            "\t  END\n"
            "\tprint(run())\n"
            "\tprint(holder.counter.current)\n"
            "END FUNCTION main\n"),
        "1\n0\n3\n3\n100\n101\n102\n103\n0\n1\n2\n"
        "0\n1\n2\n2\n");

    /* A SHARED array element place advances through its
       alias, and a place nested through a non-final
       reference field writes back into the shared cell. */
    expect_both_modes(
        with_head(
            "PRIVATE STRUCTURE Outer:\n"
            "\tPUBLIC MUTABLE REFERENCE FIELD inner: Holder\n"
            "END STRUCTURE Outer\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE shared_counters: "
            "SHARED ARRAY OF Counter = ARRAY NEW "
            "Counter(current: 0, limit: 2) END AS SHARED "
            "ARRAY OF Counter\n"
            "\tIMMUTABLE VALUE VARIABLE shared_alias: "
            "SHARED ARRAY OF Counter = shared_counters\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "shared_counters AT 0:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint((shared_alias AT 0).current)\n"
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tMUTABLE VALUE VARIABLE outer: Outer = NEW "
            "Outer(inner: holder)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "outer.inner.counter:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint(holder.counter.current)\n"
            "END FUNCTION main\n"),
        "0\n1\n2\n0\n1\n2\n3\n");

    /* A body error unwinds through DEFER with the place
       already advanced exactly once; an error inside
       next itself stores nothing, as a mutable-self
       method call on the place would. */
    expect_runtime_error(
        main_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tDEFER print(holder.counter.current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tprint(n)\n"
            "\t\tprint(1 / 0)\n"
            "\t  END\n"),
        "0\n1\n");
    expect_runtime_error(
        "PRIVATE STRUCTURE Boom:\n"
        "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
        "END STRUCTURE Boom\n"
        "IMPLEMENT Iterator OF integer FOR Boom:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Boom) "
        "RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tBIND SELF.current + 1 TO SELF.current\n"
        "\t\tprint(1 / 0)\n"
        "\t\tRETURN None\n"
        "\t  END FUNCTION next\n"
        "END IMPLEMENT Boom\n"
        "PRIVATE STRUCTURE BoomHolder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD boom: Boom\n"
        "END STRUCTURE BoomHolder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE holder: BoomHolder = NEW "
        "BoomHolder(boom: NEW Boom(current: 0))\n"
        "\tDEFER print(holder.boom.current)\n"
        "\tFOR IMMUTABLE VALUE n: integer IN holder.boom:\n"
        "\t\tprint(n)\n"
        "\t  END\n"
        "END FUNCTION main\n",
        "0\n");

    /* Adapter and dynamic places are shared cursors:
       BREAK resumes through the place, and an immutable
       adapter field iterates. Builtin places keep their
       snapshot semantics, and a temporary, a
       temporary-rooted place, and a named binding are
       unchanged. */
    expect_both_modes(
        main_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.cursor:\n"
            "\t\tprint(n)\n"
            "\t\tBREAK\n"
            "\t  END\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.cursor:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.frozen_cursor:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.dyn:\n"
            "\t\tprint(n)\n"
            "\t\tBREAK\n"
            "\t  END\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.dyn:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tFOR IMMUTABLE VALUE x: integer IN "
            "holder.values:\n"
            "\t\tprint(x)\n"
            "\t\tBIND 99 TO holder.values AT 1\n"
            "\t  END\n"
            "\tprint(holder.values AT 1)\n"
            "\tFOR IMMUTABLE VALUE pair: (string, "
            "integer) IN holder.table:\n"
            "\t\tprint(pair.0)\n"
            "\t\tprint(pair.1)\n"
            "\t\tholder.table.insert(\"b\", 2)\n"
            "\t  END\n"
            "\tprint(len(holder.table))\n"
            "\tFOR IMMUTABLE VALUE c: character IN "
            "holder.text:\n"
            "\t\tprint(c)\n"
            "\t  END\n"
            "\tFOR IMMUTABLE VALUE n: integer IN NEW "
            "Counter(current: 0, limit: 2):\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "make_holder().frozen:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tMUTABLE VALUE VARIABLE named: Counter = NEW "
            "Counter(current: 0, limit: 3)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN named:\n"
            "\t\tprint(n)\n"
            "\t\tBREAK\n"
            "\t  END\n"
            "\tprint(named.current)\n"),
        "10\n20\n30\n4\n5\n7\n8\n1\n2\n3\n99\na\n1\n2\n"
        "a\nb\n0\n1\n50\n51\n0\n1\n");

    /* A container Iterator implement in a place: the
       bare form drains copy-on-write so an alias keeps
       its elements, the SHARED form drains through its
       alias, and array-element and map-entry container
       places advance the same way. */
    expect_both_modes(
        "IMPLEMENT Iterator OF string FOR ARRAY OF "
        "integer:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE Maybe OF "
        "string:\n"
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
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe "
        "OF string:\n"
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
        "PRIVATE STRUCTURE Bags:\n"
        "\tPUBLIC MUTABLE VALUE FIELD bare: ARRAY OF "
        "integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD shared: SHARED "
        "ARRAY OF integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD bares: ARRAY OF "
        "(ARRAY OF integer)\n"
        "\tPUBLIC MUTABLE VALUE FIELD by_name: Map OF "
        "string TO (ARRAY OF integer)\n"
        "END STRUCTURE Bags\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE bags: Bags = NEW "
        "Bags(bare: ARRAY 1, 2 END, shared: ARRAY 1, 2 "
        "END AS SHARED ARRAY OF integer, bares: ARRAY "
        "ARRAY 1, 2 END END, by_name: Map OF string TO "
        "(ARRAY OF integer) { \"a\": ARRAY 1, 2 END })\n"
        "\tIMMUTABLE VALUE VARIABLE bare_alias: ARRAY OF "
        "integer = bags.bare\n"
        "\tIMMUTABLE VALUE VARIABLE shared_alias: SHARED "
        "ARRAY OF integer = bags.shared\n"
        "\tFOR IMMUTABLE VALUE s: string IN bags.bare:\n"
        "\t\tprint(s)\n"
        "\t\tBREAK\n"
        "\t  END\n"
        "\tprint(len(bags.bare))\n"
        "\tprint(len(bare_alias))\n"
        "\tFOR IMMUTABLE VALUE s: string IN bags.bare:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(bags.bare))\n"
        "\tFOR IMMUTABLE VALUE s: string IN bags.shared:\n"
        "\t\tprint(s)\n"
        "\t\tBREAK\n"
        "\t  END\n"
        "\tprint(len(shared_alias))\n"
        "\tFOR IMMUTABLE VALUE s: string IN bags.shared:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(bags.shared))\n"
        "\tFOR IMMUTABLE VALUE s: string IN bags.bares "
        "AT 0:\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(bags.bares AT 0))\n"
        "\tFOR IMMUTABLE VALUE s: string IN bags.by_name "
        "AT \"a\":\n"
        "\t\tprint(s)\n"
        "\t  END\n"
        "\tprint(len(bags.by_name AT \"a\"))\n"
        "END FUNCTION main\n",
        "bare\n1\n2\nbare\n0\nshared\n1\nshared\n0\n"
        "bare\nbare\n0\nbare\nbare\n0\n");

    /* A generic iterator in a generic field place, and
       a generic drain over that place. */
    expect_both_modes(
        with_head(
            "FROM std IMPORT typing\n"
            "PRIVATE GENERIC STRUCTURE Box WHERE T: "
            "typing::AnyType:\n"
            "\tPUBLIC MUTABLE VALUE FIELD it: T\n"
            "END STRUCTURE Box\n"
            "PRIVATE GENERIC FUNCTION drain_box(MUTABLE "
            "VALUE box: Box OF T) WHERE T: Iterator OF "
            "integer RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tFOR IMMUTABLE VALUE n: integer IN box.it:\n"
            "\t\tBIND total + n TO total\n"
            "\t  END\n"
            "\tRETURN total\n"
            "END FUNCTION drain_box\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE box: Box OF Counter "
            "= NEW Box OF Counter(it: NEW "
            "Counter(current: 0, limit: 3))\n"
            "\tprint(drain_box OF Counter(box))\n"
            "\tprint(box.it.current)\n"
            "\tFOR IMMUTABLE VALUE n: integer IN box.it:\n"
            "\t\tprint(n)\n"
            "\t  END\n"
            "\tprint(box.it.current)\n"
            "END FUNCTION main\n"),
        "3\n0\n0\n1\n2\n3\n");

    /* The place must be mutable, exactly as a
       mutable-self receiver: an immutable root, an
       immutable field, and an immutable dynamic field
       are plain errors. */
    expect_plain_error_code(
        main_body(
            "\tIMMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.counter:\n"
            "\t\tprint(n)\n"
            "\t  END\n"),
        "immutable", "E0601");
    expect_plain_error_code(
        main_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.frozen:\n"
            "\t\tprint(n)\n"
            "\t  END\n"),
        "immutable value field", "E0601");
    expect_plain_error_code(
        main_body(
            "\tMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.frozen_dyn:\n"
            "\t\tprint(n)\n"
            "\t  END\n"),
        "immutable value field", "E0601");
    expect_plain_error_code(
        main_body(
            "\tIMMUTABLE VALUE VARIABLE holder: Holder = "
            "make_holder()\n"
            "\tFOR IMMUTABLE VALUE n: integer IN "
            "holder.dyn:\n"
            "\t\tprint(n)\n"
            "\t  END\n"),
        "immutable", "E0601");
}
