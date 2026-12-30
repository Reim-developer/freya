#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: s += chunk was quadratic under the JIT while
   linear on the VM (audit 2026-12-25, P1: 80k appends, VM
   55 ms, JIT 12.9 s). The VM
   CONCAT store-back peek drops the local's reference when the
   left string's only owners are that local (or its cell) and
   the operand temporary, so the append grows in place; the
   JIT general CONCAT had no equivalent and copied the whole
   string per append. The JIT now routes a CONCAT directly
   followed by STORE_LOCAL through a helper applying the
   same refcount-2 same-slot check on both architectures.
   Aliasing must still copy: a
   second variable, a snapshot held across the loop, a capture
   reading the cell, self-append s += s, and a right side that
   mutates the target through a capture all keep their exact
   values, on the VM and the JIT alike. The allocation count
   is the teeth: 20000 JIT appends allocate geometrically,
   where copying per append allocated per iteration. */
void test_regression_134_string_append_storeback(void) {
    const char *source =
        "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE Result OF string AND string:\n"
        "\tRETURN Failure(\"nope\")\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE s: string = \"a\"\n"
        "\tIMMUTABLE VALUE VARIABLE alias: string = s\n"
        "\tBIND s + \"b\" TO s\n"
        "\tprint(alias)\n"
        "\tprint(s)\n"
        "\tBIND s + s TO s\n"
        "\tprint(s)\n"
        "\tMUTABLE VALUE VARIABLE held: string = \"x\"\n"
        "\tIMMUTABLE VALUE VARIABLE snapshot: string = held\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tBIND held + \"y\" TO held\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(snapshot)\n"
        "\tprint(held)\n"
        "\tMUTABLE VALUE VARIABLE cell: string = \"c\"\n"
        "\tIMMUTABLE VALUE VARIABLE read_cell: Function() RETURNS IMMUTABLE VALUE string = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE cell () RETURNS IMMUTABLE VALUE string THEN cell\n"
        "\tBIND cell + \"d\" TO cell\n"
        "\tprint(read_cell())\n"
        "\tMUTABLE VALUE VARIABLE m: string = \"a\"\n"
        "\tIMMUTABLE VALUE VARIABLE poke: Function() RETURNS IMMUTABLE VALUE string = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE m () RETURNS IMMUTABLE VALUE string:\n"
        "\t\tBIND m + \"X\" TO m\n"
        "\t\tRETURN \"b\"\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE chunk: string = poke()\n"
        "\tBIND m + chunk TO m\n"
        "\tprint(m)\n"
        "\tMUTABLE VALUE VARIABLE t: string = \"a\"\n"
        "\tIMMUTABLE VALUE VARIABLE poke2: Function() RETURNS IMMUTABLE VALUE string = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE t () RETURNS IMMUTABLE VALUE string:\n"
        "\t\tBIND t + \"X\" TO t\n"
        "\t\tRETURN \"b\"\n"
        "\tEND\n"
        "\tBIND t + poke2() TO t\n"
        "\tprint(t)\n"
        "\tMUTABLE VALUE VARIABLE e: string = \"keep\"\n"
        "\tIMMUTABLE VALUE VARIABLE outcome: Result OF string AND string = boom()\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tBIND e + value TO e\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(e)\n"
        "\tMUTABLE VALUE VARIABLE arr: ARRAY OF string = ARRAY \"p\" END\n"
        "\tBIND arr AT 0 + \"q\" TO arr AT 0\n"
        "\tprint(arr AT 0)\n"
        "END FUNCTION main\n";
    const char *expected =
        "a\nab\nabab\nx\nxyyy\ncd\naXb\nab\nnope\nkeep\npq\n";
    const char *growth =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE text: string = EMPTY STRING\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 20000:\n"
        "\t\tBIND text + \"0123456789\" TO text\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(text.byte_len())\n"
        "END FUNCTION main\n";
    RunResult plain = run_source_options(source, 0, 1);
    RunResult jit = run_source_options(source, 1, 1);
    size_t baseline;
    size_t allocations_before;
    size_t jit_allocations;
    RunResult grown;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status,
                                  plain.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, plain.output);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    baseline = freya_runtime_live_objects();
    allocations_before = freya_runtime_total_allocations();
    grown = run_source_options(growth, 1, 1);
    jit_allocations =
        freya_runtime_total_allocations() - allocations_before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, grown.status,
                                  grown.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200000\n", grown.output);
    /* Geometric growth: dozens of allocations. Copying per
       append was one fresh string per iteration, over 20000. */
    TEST_ASSERT_TRUE_MESSAGE(
        jit_allocations < 500,
        "JIT string append allocates per iteration");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "string append growth leaked");
}
