#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the last read of an IMMUTABLE VALUE
   structure, tuple, or enumeration local copied it,
   allocating a fresh field or payload array, even though
   the binding can never be rebound, its place cannot be
   aliased (the checker rejects a reference binding to an
   immutable place), and nothing could observe the
   original after the read. The explicit mode is the
   proof, exactly as for a mutable value binding: when
   the compiler proves a read is the binding's last use in
   its loop region, is not captured into a shared cell,
   and is not reachable through a reference or a deferred
   cleanup, the read moves with TAKE_LOCAL instead of
   copying. The allocation bound is the teeth: the
   copying return and transfer below allocated three
   times per trip (build, return copy, transfer copy);
   the move allocates once, for the build alone. The
   behavior cases pin the proof obligations: a source
   read after the transfer, a source outside the loop, an
   immutable capture, a reference parameter, a deferred
   cleanup, shadowing, a branch return, and an error
   after the transfer all keep their exact values in the
   VM and the JIT. */

static void expect_both(const char *source, int status,
                        const char *output) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "move program did not compile");
#endif
}

#define WIDE_HEAD                                              \
    "PRIVATE STRUCTURE Wide:\n"                                \
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD h: integer\n"                \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"              \
    "END STRUCTURE Wide\n"

static void expect_one_allocation_per_trip(int jit_enabled) {
    static const char *const source =
        WIDE_HEAD
        "PRIVATE FUNCTION make(IMMUTABLE VALUE n: integer) "
        "RETURNS IMMUTABLE VALUE Wide:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(n, 7, "
        "\"alpha\")\n"
        "\tRETURN item\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE item: Wide = make(i)\n"
        "\t\tIMMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\t\tBIND total + copy.a + copy.h TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    RunResult warm = run_source_options(source, jit_enabled, 1);
    size_t before;
    size_t delta;
    RunResult hot;
    char message[160];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, warm.status,
                                  warm.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200130000\n", warm.output);
    before = freya_runtime_total_allocations();
    hot = run_source_options(source, jit_enabled, 1);
    delta = freya_runtime_total_allocations() - before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200130000\n", hot.output);
    snprintf(message, sizeof message,
             "immutable return and transfer loop allocated "
             "%zu times over 20000 trips (jit=%d): the "
             "last-use copy is back",
             delta, jit_enabled);
    /* One structure build per trip plus compile-time
       constants; the copying return and transfer paid
       three allocations per trip. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 30000, message);
}

void test_regression_229_immutable_value_move_elision(void) {
    size_t baseline = freya_runtime_live_objects();

    expect_one_allocation_per_trip(1);
    expect_one_allocation_per_trip(0);

    /* A source read after the transfer, and a source
       declared outside the loop, keep the copy: mutation
       of the copy is never observed through the source. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\tBIND copy.a + 10 TO copy.a\n"
        "\tprint(item.a)\n"
        "\tprint(copy.a)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tMUTABLE VALUE VARIABLE each: Wide = item\n"
        "\t\tBIND each.a + i TO each.a\n"
        "\t\tBIND total + each.a TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(item.a)\n"
        "END FUNCTION main\n",
        0, "1\n11\n6\n1\n");

    /* An immutable capture copies at creation, so a later
       transfer moves the slot without touching the
       captured snapshot. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(3, 7, "
        "\"alpha\")\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE "
        "IMMUTABLE VALUE item () RETURNS IMMUTABLE VALUE "
        "integer THEN item.a\n"
        "\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\tBIND copy.a + 10 TO copy.a\n"
        "\tprint(read())\n"
        "\tprint(copy.a)\n"
        "END FUNCTION main\n",
        0, "3\n13\n");

    /* A reference parameter names the place during the
       call; the transfer after it still snapshots. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION peek(IMMUTABLE REFERENCE item: "
        "Wide) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN item.a\n"
        "END FUNCTION peek\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(4, 7, "
        "\"alpha\")\n"
        "\tprint(peek(item))\n"
        "\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\tBIND copy.a + 10 TO copy.a\n"
        "\tprint(item.a)\n"
        "\tprint(copy.a)\n"
        "END FUNCTION main\n",
        0, "4\n4\n14\n");

    /* A deferred cleanup observes the value at exit time,
       after the return value is computed. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION make() RETURNS IMMUTABLE VALUE "
        "Wide:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(5, 7, "
        "\"alpha\")\n"
        "\tDEFER print(item.a)\n"
        "\tRETURN item\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = make()\n"
        "\tprint(item.a)\n"
        "END FUNCTION main\n",
        0, "5\n5\n");

    /* A return inside a branch moves only on that path;
       shadowing keeps both bindings apart. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION pick(IMMUTABLE VALUE flag: "
        "boolean) RETURNS IMMUTABLE VALUE Wide:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tIF flag:\n"
        "\t\tRETURN item\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\tBIND copy.a + 100 TO copy.a\n"
        "\tRETURN copy\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(pick(TRUE).a)\n"
        "\tprint(pick(FALSE).a)\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(2, 7, "
        "\"outer\")\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE item: Wide = NEW "
        "Wide(9, 7, \"inner\")\n"
        "\t\tIMMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\t\tprint(copy.a)\n"
        "\tEND\n"
        "\tprint(item.a)\n"
        "END FUNCTION main\n",
        0, "1\n101\n9\n2\n");

    /* An immutable value parameter transfers on return
       without touching the caller's binding; tuple,
       enumeration payload, pattern, and loop bindings move
       the same way. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION identity(IMMUTABLE VALUE item: Wide) "
        "RETURNS IMMUTABLE VALUE Wide:\n"
        "\tRETURN item\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tMUTABLE VALUE VARIABLE result: Wide = "
        "identity(item)\n"
        "\tBIND result.a + 10 TO result.a\n"
        "\tprint(result.a)\n"
        "\tprint(item.a)\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, string) = "
        "(42, \"freya\")\n"
        "\tIMMUTABLE VALUE VARIABLE moved: (integer, string) = "
        "pair\n"
        "\tprint(MATCH moved { CASE (IMMUTABLE VALUE n, "
        "IMMUTABLE VALUE s) THEN n })\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF Wide = "
        "Some(NEW Wide(8, 7, \"alpha\"))\n"
        "\tprint(MATCH maybe { CASE Some(IMMUTABLE VALUE "
        "inner) THEN inner.a, CASE None THEN 0 })\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE entry: Wide IN ARRAY NEW "
        "Wide(1, 7, \"a\"), NEW Wide(2, 7, \"b\") END:\n"
        "\t\tIMMUTABLE VALUE VARIABLE taken: Wide = entry\n"
        "\t\tBIND total + taken.a TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        0, "11\n1\n42\n8\n3\n");

    /* An error after the transfer unwinds through the
       deferred cleanup exactly once. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION fail(IMMUTABLE VALUE item: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN item.a DIV 0\n"
        "END FUNCTION fail\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tIMMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tprint(fail(item))\n"
        "END FUNCTION main\n",
        1, "cleanup\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "move elision leaked or double-released a value");
}
