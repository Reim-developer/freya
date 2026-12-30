#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: the last read of a MUTABLE VALUE structure,
   tuple, or enumeration local copied it, allocating a fresh
   field array and retaining every heap field, even though
   the slot was released immediately afterwards and nothing
   could observe the original again. The explicit mode is
   what makes the proof: a value binding is not an alias,
   so when the compiler proves a read is the binding's last
   use in its loop region, is not captured, and is not
   reachable through a reference or a deferred cleanup, the
   read moves with TAKE_LOCAL instead of copying. The
   allocation bound is the teeth: the copying return and
   transfer below allocated three times per trip (build,
   return copy, transfer copy); the move allocates once,
   for the build alone. The behavior cases pin the proof
   obligations: a source read after the transfer, a source
   outside the loop, a reference alias, a mutable capture,
   a deferred cleanup, method self write-back, shadowing,
   self-assignment, and an error after the transfer all
   keep their exact values in the VM and the JIT. */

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
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(n, 7, "
        "\"alpha\")\n"
        "\tBIND item.a + 1 TO item.a\n"
        "\tRETURN item\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tMUTABLE VALUE VARIABLE item: Wide = make(i)\n"
        "\t\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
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
    TEST_ASSERT_EQUAL_STRING("200150000\n", warm.output);
    before = freya_runtime_total_allocations();
    hot = run_source_options(source, jit_enabled, 1);
    delta = freya_runtime_total_allocations() - before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                  hot.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200150000\n", hot.output);
    snprintf(message, sizeof message,
             "return and transfer loop allocated %zu times "
             "over 20000 trips (jit=%d): the last-use copy "
             "is back",
             delta, jit_enabled);
    /* One structure build per trip plus compile-time
       constants; the copying return and transfer paid
       three allocations per trip. */
    TEST_ASSERT_TRUE_MESSAGE(delta < 30000, message);
}

void test_regression_228_mutable_value_move_elision(void) {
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
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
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

    /* A reference alias observes the source place, so the
       transfer keeps its snapshot. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: Wide = item\n"
        "\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\tBIND 99 TO alias.a\n"
        "\tprint(copy.a)\n"
        "\tprint(item.a)\n"
        "\tprint(alias.a)\n"
        "END FUNCTION main\n",
        0, "1\n99\n99\n");

    /* A mutable capture shares the binding itself. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(3, 7, "
        "\"alpha\")\n"
        "\tIMMUTABLE VALUE VARIABLE read: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE "
        "MUTABLE VALUE item () RETURNS IMMUTABLE VALUE "
        "integer THEN item.a\n"
        "\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\tBIND copy.a + 10 TO copy.a\n"
        "\tprint(read())\n"
        "\tprint(item.a)\n"
        "\tprint(copy.a)\n"
        "END FUNCTION main\n",
        0, "3\n3\n13\n");

    /* A deferred cleanup observes the value at exit time,
       after the return value is computed. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION make() RETURNS IMMUTABLE VALUE "
        "Wide:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(5, 7, "
        "\"alpha\")\n"
        "\tDEFER print(item.a)\n"
        "\tBIND item.a + 1 TO item.a\n"
        "\tRETURN item\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = make()\n"
        "\tprint(item.a)\n"
        "END FUNCTION main\n",
        0, "6\n6\n");

    /* Method self writes back to the receiver even when
       the method returns self. */
    expect_both(
        WIDE_HEAD
        "IMPLEMENT Wide:\n"
        "\tPUBLIC FUNCTION bumped(MUTABLE VALUE SELF: Wide) "
        "RETURNS IMMUTABLE VALUE Wide:\n"
        "\t\tBIND SELF.a + 1 TO SELF.a\n"
        "\t\tRETURN SELF\n"
        "\tEND FUNCTION bumped\n"
        "END IMPLEMENT Wide\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tMUTABLE VALUE VARIABLE result: Wide = "
        "item.bumped()\n"
        "\tprint(result.a)\n"
        "\tprint(item.a)\n"
        "END FUNCTION main\n",
        0, "2\n2\n");

    /* A return inside a branch moves only on that path;
       shadowing and self-assignment keep their values. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION pick(IMMUTABLE VALUE flag: "
        "boolean) RETURNS IMMUTABLE VALUE Wide:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tIF flag:\n"
        "\t\tRETURN item\n"
        "\tEND\n"
        "\tBIND item.a + 100 TO item.a\n"
        "\tRETURN item\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tprint(pick(TRUE).a)\n"
        "\tprint(pick(FALSE).a)\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(2, 7, "
        "\"outer\")\n"
        "\tIF TRUE:\n"
        "\t\tMUTABLE VALUE SHADOW VARIABLE item: Wide = NEW "
        "Wide(9, 7, \"inner\")\n"
        "\t\tMUTABLE VALUE VARIABLE copy: Wide = item\n"
        "\t\tprint(copy.a)\n"
        "\tEND\n"
        "\tprint(item.a)\n"
        "\tBIND item TO item\n"
        "\tprint(item.a)\n"
        "END FUNCTION main\n",
        0, "1\n101\n9\n2\n2\n");

    /* A mutable value parameter transfers on return
       without touching the caller's binding; tuple and
       enumeration payload bindings move the same way. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION identity(MUTABLE VALUE item: Wide) "
        "RETURNS IMMUTABLE VALUE Wide:\n"
        "\tBIND item.a + 1 TO item.a\n"
        "\tRETURN item\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tMUTABLE VALUE VARIABLE result: Wide = "
        "identity(item)\n"
        "\tprint(result.a)\n"
        "\tprint(item.a)\n"
        "\tMUTABLE VALUE VARIABLE pair: (integer, string) = "
        "(42, \"freya\")\n"
        "\tMUTABLE VALUE VARIABLE moved: (integer, string) = "
        "pair\n"
        "\tprint(MATCH moved { CASE (IMMUTABLE VALUE n, "
        "IMMUTABLE VALUE s) THEN n })\n"
        "\tMUTABLE VALUE VARIABLE maybe: Maybe OF Wide = "
        "Some(NEW Wide(8, 7, \"alpha\"))\n"
        "\tprint(MATCH maybe { CASE Some(MUTABLE VALUE "
        "inner) THEN inner.a, CASE None THEN 0 })\n"
        "END FUNCTION main\n",
        0, "2\n1\n42\n8\n");

    /* An error after the transfer unwinds through the
       deferred cleanup exactly once. */
    expect_both(
        WIDE_HEAD
        "PRIVATE FUNCTION fail(MUTABLE VALUE item: Wide) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tBIND item.a + 1 TO item.a\n"
        "\tRETURN item.a DIV 0\n"
        "END FUNCTION fail\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE item: Wide = NEW Wide(1, 7, "
        "\"alpha\")\n"
        "\tDEFER print(\"cleanup\")\n"
        "\tprint(fail(item))\n"
        "END FUNCTION main\n",
        1, "cleanup\n");

    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "move elision leaked or double-released a value");
}
