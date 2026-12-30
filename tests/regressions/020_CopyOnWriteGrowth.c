#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: array/string growth used to copy the whole value on
   every push/pop/insert/remove and every string append, making
   builder loops quadratic. Growth is now copy-on-write: a
   receiver whose only owners are the method temporary and the
   writeback local (or a uniquely owned string temporary, or the
   s += x writeback shape) mutates in place with geometric
   capacity, while any alias, iterator source, or capture forces
   the documented copy. Aliases must never observe a mutating
   method, element assignment stays shared, an iterator keeps
   its snapshot, and builder loops allocate logarithmically. */
void test_regression_020_copy_on_write_growth(void) {
    const char *source =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 3, 1, 2 END\n"
        "\tMUTABLE VALUE VARIABLE alias: ARRAY OF integer = xs\n"
        "\tBIND 30 TO xs AT 0\n"
        "\tprint(alias AT 0)\n"
        "\txs.push(4)\n"
        "\tprint(len(xs))\n"
        "\tprint(len(alias))\n"
        "\tprint(xs.pop().value_or(-1))\n"
        "\tprint(len(alias))\n"
        "\txs.insert(0, 9)\n"
        "\tprint(xs AT 0)\n"
        "\tprint(alias AT 0)\n"
        "\tprint(xs.remove(0).value_or(-1))\n"
        "\tprint(len(alias))\n"
        "\txs.sort()\n"
        "\tprint(xs AT 0)\n"
        "\tprint(alias AT 0)\n"
        "\txs.reverse()\n"
        "\tprint(xs AT 0)\n"
        "\tprint(alias AT 0)\n"
        "\tBIND 99 TO alias AT 1\n"
        "\tprint(xs AT 1)\n"
        "\tMUTABLE VALUE VARIABLE seen: integer = 0\n"
        "\tFOR IMMUTABLE VALUE x: integer IN xs:\n"
        "\t\tBIND seen + x TO seen\n"
        "\t\txs.push(7)\n"
        "\tEND\n"
        "\tprint(seen)\n"
        "\tprint(len(xs))\n"
        "\tMUTABLE VALUE VARIABLE captured: ARRAY OF integer = ARRAY 1 END\n"
        "\tIMMUTABLE VALUE VARIABLE read_len: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE captured () RETURNS IMMUTABLE VALUE integer THEN len(captured)\n"
        "\tcaptured.push(2)\n"
        "\tprint(read_len())\n"
        "\tIMMUTABLE VALUE VARIABLE frozen: ARRAY OF integer = captured\n"
        "\tIMMUTABLE VALUE VARIABLE read_frozen: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE frozen () RETURNS IMMUTABLE VALUE integer THEN len(frozen)\n"
        "\tcaptured.push(3)\n"
        "\tprint(read_frozen())\n"
        "\tprint(len(captured))\n"
        "\tMUTABLE VALUE VARIABLE s: string = \"a\"\n"
        "\tIMMUTABLE VALUE VARIABLE t: string = s\n"
        "\tBIND s + \"b\" TO s\n"
        "\tprint(t)\n"
        "\tprint(s)\n"
        "\tIMMUTABLE VALUE VARIABLE u: string = s + \"c\"\n"
        "\tprint(s)\n"
        "\tprint(u)\n"
        "\tMUTABLE VALUE VARIABLE grown: ARRAY OF integer = ARRAY END\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5000:\n"
        "\t\tgrown.push(i)\n"
        "\tEND\n"
        "\tprint(len(grown))\n"
        "\tprint(grown AT 4999)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5000:\n"
        "\t\tBIND total + grown.pop().value_or(0) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tMUTABLE VALUE VARIABLE text: string = EMPTY STRING\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5000:\n"
        "\t\tBIND text + \"x\" TO text\n"
        "\tEND\n"
        "\tprint(text.byte_len())\n"
        "END FUNCTION main\n";
    const char *expected =
        "30\n4\n3\n4\n3\n9\n30\n9\n3\n1\n30\n30\n30\n2\n"
        "33\n6\n2\n2\n3\na\nab\nab\nabc\n5000\n4999\n"
        "12497500\n5000\n";
    const char *growth =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE grown: ARRAY OF integer = ARRAY END\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5000:\n"
        "\t\tgrown.push(i)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE text: string = EMPTY STRING\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5000:\n"
        "\t\tBIND text + \"x\" TO text\n"
        "\tEND\n"
        "\tprint(len(grown) + text.byte_len())\n"
        "END FUNCTION main\n";
    size_t baseline = freya_runtime_live_objects();
    size_t allocations_before = freya_runtime_total_allocations();
    RunResult plain = run_source_options(growth, 0, 1);
    size_t plain_allocations =
        freya_runtime_total_allocations() - allocations_before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status, plain.diagnostics);
    TEST_ASSERT_EQUAL_STRING("10000\n", plain.output);
    plain = run_source_options(source, 0, 1);
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status, plain.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, plain.output);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    /* 5000 pushes + 5000 appends: geometric growth keeps this
       in the dozens; copying per operation was over 10000
       allocations. (Pop is excluded: its Maybe result is a
       fresh allocation per call by design.) */
    TEST_ASSERT_TRUE_MESSAGE(plain_allocations < 500,
                             "builder loops allocate per operation");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "copy-on-write growth leaked");
}
