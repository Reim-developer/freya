#include <stdio.h>
#include <string.h>

#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a callee or callback whose body mutated or
   probed a local collection through a core method paid a
   native frame per trip, even where the same body written
   in the caller ran the collection probe, array push,
   enumeration, and cold inline forms, because the general
   leaf rule barred every core method but the map and
   and_then rewrite: the writeback slot named a callee
   local. A core method that enters no function and
   suspends nothing now splices with its body, the
   transform rebasing the writeback slot into the inline
   locals so the inline forms and the shared helper alike
   observe and write the merged frame's slot, with the
   span resolved in the callee through the frame
   attribution. Iterator methods, array sort (its
   comparator enters a function and its trailing place
   operands name frame locals), and the task, channel,
   and callback methods keep the callee unspliced. The
   native call counts are the teeth: the hot map,
   push and pop, contains, callback, nested, set, defer,
   and method loops entered a native frame per trip
   before and enter none after. Copy-on-write aliases,
   shared aliases, snapshots, clone and share, string
   and wrapping methods, a method self writeback, a
   reference parameter under the sort comparator guard,
   error spans, defer order, generator and asynchronous
   callers, recursion to the shared depth limit, and
   on-stack replacement all stay exact against the VM. */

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

static void expect_hot(const char *label, const char *source,
                       const char *expected) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    char message[128];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    snprintf(message, sizeof message,
             "%s: hot loop still entered native frames: "
             "%zu calls over 20000 trips",
             label, jit.stats.jit_calls);
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_calls < 10,
                             message);
#else
    (void)label;
    (void)message;
#endif
}

void test_regression_302_core_method_writeback_splice(void) {
    size_t baseline = freya_runtime_live_objects();

    /* The map probe and the push and pop forms run in
       the spliced body exactly as written in the caller:
       per trip i the result is i, and the sum over 20000
       trips is 199990000. */
    expect_hot(
        "map callee",
        "PRIVATE FUNCTION work(MUTABLE VALUE m: SHARED Map "
        "OF string TO integer, IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tm.insert(\"k\", x)\n"
        "\tRETURN m.get(\"k\").value_or(0)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE m: SHARED Map OF string "
        "TO integer = Map OF string TO integer { \"k\": 0, "
        "\"a\": 1, \"b\": 2 } AS SHARED Map OF string TO "
        "integer\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + work(m, i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(m))\n"
        "END FUNCTION main\n",
        "199990000\n3\n");
    expect_hot(
        "push pop callee",
        "PRIVATE FUNCTION work(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\ta.push(x)\n"
        "\tRETURN a.pop().value_or(0)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 1, 2, 3, 4, 5, 6, 7, 8 END AS "
        "SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + work(a, i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(a))\n"
        "END FUNCTION main\n",
        "199990000\n8\n");
    expect_hot(
        "contains callee",
        "PRIVATE FUNCTION work(IMMUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF a.contains(x):\n"
        "\t\tRETURN 1\n"
        "\tEND\n"
        "\tRETURN 0\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 10, 20, 30, 40 END AS SHARED "
        "ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + work(a, 30) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "20000\n");
    expect_hot(
        "callback push pop",
        "PRIVATE FUNCTION apply(IMMUTABLE VALUE cb: "
        "Function(IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE integer, IMMUTABLE VALUE x: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN cb(x)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 1, 2, 3, 4, 5, 6, 7, 8 END AS "
        "SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE cb: "
        "Function(IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION "
        "CAPTURE MUTABLE VALUE a (IMMUTABLE VALUE x: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\ta.push(x)\n"
        "\t\tRETURN a.pop().value_or(0)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + apply(cb, i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(a))\n"
        "END FUNCTION main\n",
        "199990000\n8\n");

    /* A nested body: the outer callee calls the inner
       core-method callee twice per trip, so trip i
       contributes 2i + 1 and the sum is 400000000. A set
       built in the callee adds and probes its own local.
       A defer body carrying a core method splices with
       its cleanup, and a method mutating its own fields
       through core methods splices with the self
       writeback. */
    expect_hot(
        "nested core callee",
        "PRIVATE FUNCTION inner(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\ta.push(x)\n"
        "\tRETURN a.pop().value_or(0)\n"
        "END FUNCTION inner\n"
        "PRIVATE FUNCTION outer(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN inner(a, x) + inner(a, x + 1)\n"
        "END FUNCTION outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + outer(a, i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(a))\n"
        "END FUNCTION main\n",
        "400000000\n1\n");
    expect_hot(
        "set callee",
        "PRIVATE FUNCTION work(MUTABLE VALUE s: SHARED Set "
        "OF integer, IMMUTABLE VALUE x: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\ts.add(x)\n"
        "\tIF s.contains(x):\n"
        "\t\ts.remove(x)\n"
        "\t\tRETURN 3\n"
        "\tEND\n"
        "\tRETURN 0\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE s: SHARED Set OF "
        "integer = Set OF integer { 1, 2 } AS SHARED Set "
        "OF integer\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + work(s, i + 10) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(s))\n"
        "END FUNCTION main\n",
        "60000\n2\n");
    expect_hot(
        "defer core callee",
        "PRIVATE STRUCTURE Res:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Res\n"
        "IMPLEMENT Res:\n"
        "\tPUBLIC FUNCTION close(MUTABLE VALUE SELF: Res) "
        "RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF.n + 1 TO SELF.n\n"
        "\tEND FUNCTION close\n"
        "END IMPLEMENT Res\n"
        "PRIVATE FUNCTION work(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE r: Res = NEW Res(n: x)\n"
        "\tDEFER r.close()\n"
        "\ta.push(x)\n"
        "\tRETURN a.pop().value_or(0) + r.n\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + work(a, i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(a))\n"
        "END FUNCTION main\n",
        "399980000\n1\n");
    expect_hot(
        "method core fields",
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF "
        "integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD counts: Map OF "
        "string TO integer\n"
        "END STRUCTURE Box\n"
        "IMPLEMENT Box:\n"
        "\tPUBLIC FUNCTION add(MUTABLE VALUE SELF: Box, "
        "IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\tSELF.items.push(x)\n"
        "\t\tSELF.counts.insert(\"n\", 3)\n"
        "\t\tRETURN SELF.items.pop().value_or(0)\n"
        "\tEND FUNCTION add\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE box: Box = NEW Box(items: "
        "ARRAY 1, 2 END, counts: Map OF string TO integer "
        "{ \"n\": 0 })\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND total + box.add(i) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(box.items))\n"
        "\tprint(box.counts.get(\"n\").value_or(0))\n"
        "END FUNCTION main\n",
        "199990000\n2\n3\n");

    /* Copy-on-write: the bare parameter mutations land
       in the callee copy alone, the caller binding and
       its alias keep the original spine, and a shared
       alias observes every mutation. */
    expect_matches_vm(
        "PRIVATE FUNCTION work(MUTABLE VALUE a: ARRAY OF "
        "integer, IMMUTABLE VALUE x: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\ta.push(x)\n"
        "\ta.insert(0, x + 100)\n"
        "\tRETURN a.remove(1).value_or(0) + "
        "a.pop().value_or(0) + len(a)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: ARRAY OF integer = "
        "ARRAY 1, 2, 3 END\n"
        "\tIMMUTABLE VALUE VARIABLE alias: ARRAY OF "
        "integer = a\n"
        "\tprint(work(a, 10))\n"
        "\tprint(len(a))\n"
        "\tprint(a AT 0)\n"
        "\tprint(len(alias))\n"
        "\tprint(alias AT 0)\n"
        "END FUNCTION main\n",
        "14\n3\n1\n3\n1\n");
    expect_matches_vm(
        "PRIVATE FUNCTION coll(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
        "integer = Map OF string TO integer { \"a\": x, "
        "\"b\": x + 1 }\n"
        "\tm.insert(\"c\", x + 2)\n"
        "\tIMMUTABLE VALUE VARIABLE removed: Maybe OF "
        "integer = m.remove(\"b\")\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF integer = Set "
        "OF integer { x, x + 1 }\n"
        "\ts.add(x + 2)\n"
        "\tIMMUTABLE VALUE VARIABLE gone: boolean = "
        "s.remove(x)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = "
        "m.get(\"c\").value_or(0) + removed.value_or(0) + "
        "len(m) + len(s)\n"
        "\tIF gone:\n"
        "\t\tBIND total + 1 TO total\n"
        "\tEND\n"
        "\tIF m.is_empty():\n"
        "\t\tBIND total + 100 TO total\n"
        "\tEND\n"
        "\tm.clear()\n"
        "\tIF m.is_empty():\n"
        "\t\tBIND total + 2 TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION coll\n"
        "PRIVATE FUNCTION strs(IMMUTABLE VALUE s: string) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN s.trim().upper() + "
        "s.lower().replace(\"a\", \"z\")\n"
        "END FUNCTION strs\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(coll(10))\n"
        "\tprint(strs(\"  AbA \"))\n"
        "\tMUTABLE VALUE VARIABLE a: ARRAY OF string = "
        "ARRAY \"pear\", \"apple\" END\n"
        "\tprint(a.reverse().join(\",\"))\n"
        "\tprint(a.join(\",\"))\n"
        "\ta.clear()\n"
        "\tprint(len(a))\n"
        "END FUNCTION main\n",
        "30\nABA  zbz \napple,pear\napple,pear\n0\n");

    /* Snapshots taken in the callee keep the pre-mutation
       contents, entries walk in insertion order, clone
       and share convert in the callee, and wrapping
       arithmetic splices with the body. */
    expect_matches_vm(
        "PRIVATE FUNCTION snap(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
        "integer = Map OF string TO integer { \"b\": x + "
        "1, \"a\": x }\n"
        "\tMUTABLE VALUE VARIABLE s: Set OF integer = Set "
        "OF integer { x + 2, x }\n"
        "\tIMMUTABLE VALUE VARIABLE keys: ARRAY OF string "
        "= m.keys()\n"
        "\tIMMUTABLE VALUE VARIABLE vals: ARRAY OF "
        "integer = m.values()\n"
        "\tIMMUTABLE VALUE VARIABLE elems: ARRAY OF "
        "integer = s.elements()\n"
        "\tMUTABLE VALUE VARIABLE sum: integer = 0\n"
        "\tFOR IMMUTABLE VALUE entry: (string, integer) IN "
        "m.entries():\n"
        "\t\tBIND sum + entry.1 TO sum\n"
        "\tEND\n"
        "\tm.insert(\"c\", 99)\n"
        "\ts.add(99)\n"
        "\tRETURN len(keys) + len(vals) + len(elems) + "
        "(vals AT 0) + (elems AT 0) + sum\n"
        "END FUNCTION snap\n"
        "PRIVATE FUNCTION conv(MUTABLE VALUE a: ARRAY OF "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF "
        "integer = a.share()\n"
        "\tshared.push(7)\n"
        "\tMUTABLE VALUE VARIABLE bare: ARRAY OF integer "
        "= shared.clone()\n"
        "\tbare.push(8)\n"
        "\tRETURN len(a) * 100 + len(shared) * 10 + "
        "len(bare)\n"
        "END FUNCTION conv\n"
        "PRIVATE FUNCTION wrap(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x.wrapping_add(1).wrapping_mul(3)\n"
        "END FUNCTION wrap\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(snap(10))\n"
        "\tMUTABLE VALUE VARIABLE a: ARRAY OF integer = "
        "ARRAY 1, 2 END\n"
        "\tprint(conv(a))\n"
        "\tprint(len(a))\n"
        "\tprint(wrap(5))\n"
        "END FUNCTION main\n",
        "50\n234\n2\n18\n");

    /* A factory closure body carrying a core method, a
       generator and an asynchronous caller, and the
       cleanup order around the writeback. */
    expect_matches_vm(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION work(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tDEFER print(\"cleanup {len(a)}\")\n"
        "\ta.push(x)\n"
        "\tRETURN a.pop().value_or(0)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION make(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer) RETURNS IMMUTABLE VALUE "
        "Function(IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "a (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\t\ta.push(x)\n"
        "\t\tRETURN a.pop().value_or(0) + len(a)\n"
        "\tEND\n"
        "END FUNCTION make\n"
        "PRIVATE GENERATOR FUNCTION gen(MUTABLE VALUE a: "
        "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE "
        "Iterator OF integer:\n"
        "\tYIELD work(a, 5)\n"
        "\tYIELD work(a, 6)\n"
        "END FUNCTION gen\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow(MUTABLE VALUE "
        "a: SHARED ARRAY OF integer) RETURNS IMMUTABLE "
        "VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tRETURN work(a, 7)\n"
        "END FUNCTION slow\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE f: "
        "Function(IMMUTABLE VALUE integer) RETURNS "
        "IMMUTABLE VALUE integer = make(a)\n"
        "\tprint(f(20))\n"
        "\tprint(gen(a).sum())\n"
        "\tprint(block_on_task(slow(a)))\n"
        "\tprint(len(a))\n"
        "END FUNCTION main\n",
        "21\ncleanup 1\ncleanup 1\n11\ncleanup 1\n7\n1\n");

    /* The sort comparator guard sees the spliced
       reference writeback exactly as the frame it
       replaced: the mutation is abandoned under the
       sort diagnostic at the callee span, and the
       deferred reads observe the pre-sort array. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION poke(MUTABLE REFERENCE xs: ARRAY "
        "OF integer) RETURNS IMMUTABLE VALUE void:\n"
        "\txs.push(99)\n"
        "END FUNCTION poke\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
        "\tDEFER print(len(xs))\n"
        "\tDEFER print(xs AT 0)\n"
        "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE "
        "xs, MUTABLE VALUE done (IMMUTABLE VALUE a: "
        "integer, IMMUTABLE VALUE b: integer) RETURNS "
        "IMMUTABLE VALUE integer:\n"
        "\t\tIF NOT done:\n"
        "\t\t\tBIND TRUE TO done\n"
        "\t\t\tpoke(xs)\n"
        "\t\tEND\n"
        "\t\tRETURN a - b\n"
        "\tEND)\n"
        "\tprint(\"sorted\")\n"
        "END FUNCTION main\n",
        "3\n3\n", "sort comparator mutated the array");

    /* An error inside the spliced body keeps the callee
       span and runs the outer cleanup; recursion through
       a core-method body lands every push, and unbounded
       recursion stops at the shared depth limit. */
    expect_error_matches_vm(
        "PRIVATE FUNCTION bad(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE a: ARRAY OF integer = "
        "ARRAY x, x + 1 END\n"
        "\ta.insert(9, x)\n"
        "\tRETURN len(a)\n"
        "END FUNCTION bad\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tDEFER print(\"outer\")\n"
        "\tprint(bad(1))\n"
        "END FUNCTION main\n",
        "outer\n", "insert index out of bounds");
    expect_matches_vm(
        "PRIVATE FUNCTION dive(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\ta.push(n)\n"
        "\tIF n LESS THAN 250:\n"
        "\t\tRETURN dive(a, n + 1)\n"
        "\tEND\n"
        "\tIF a.contains(249):\n"
        "\t\tRETURN 1\n"
        "\tEND\n"
        "\tRETURN 0\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tprint(dive(a, 0))\n"
        "\tprint(len(a))\n"
        "END FUNCTION main\n",
        "1\n252\n");
    expect_error_matches_vm(
        "PRIVATE FUNCTION dive(MUTABLE VALUE a: SHARED "
        "ARRAY OF integer, IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\ta.push(n)\n"
        "\tRETURN dive(a, n + 1)\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF "
        "integer = ARRAY 1 END AS SHARED ARRAY OF integer\n"
        "\tprint(dive(a, 0))\n"
        "END FUNCTION main\n",
        "", "recursion limit");

    /* On-stack replacement: the loop transfers to native
       code and the spliced callee runs inside it. */
    {
        RunResult jit = run_source_options(
            "PRIVATE FUNCTION work(MUTABLE VALUE m: SHARED "
            "Map OF string TO integer, IMMUTABLE VALUE x: "
            "integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tm.insert(\"k\", x)\n"
            "\tRETURN m.get(\"k\").value_or(0)\n"
            "END FUNCTION work\n"
            "PRIVATE FUNCTION run() RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tMUTABLE VALUE VARIABLE m: SHARED Map OF "
            "string TO integer = Map OF string TO integer "
            "{ \"k\": 0 } AS SHARED Map OF string TO "
            "integer\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + work(m, i) TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tRETURN total\n"
            "END FUNCTION run\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE "
            "VALUE void:\n"
            "\tprint(run())\n"
            "END FUNCTION main\n",
            1, 32);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("199990000\n", jit.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(
            jit.stats.jit_calls >= 1,
            "core method loop did not transfer to native "
            "code");
#endif
    }

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
