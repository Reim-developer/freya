#include "../test_util.h"
#include "unity.h"

/* Regression: a mutating method called through a REFERENCE
   alias, with the method compiled on the general JIT path.
   The general return helper copied the receiver back to the
   writeback slot without dereferencing the reference cell
   on either side, unlike the VM RETURN handler, so the
   mutation landed in the alias slot as a cell copy and the
   aliased variable kept the old value. Found by corpus
   case declaration-45435171. The JIT threshold is forced
   to one call so the method compiles immediately. */

void test_regression_179_jit_reference_writeback(void) {
    RunResult result = run_source_options(
        "PRIVATE CLASS Accumulator:\n"
        "\tPRIVATE MUTABLE VALUE FIELD total: integer\n\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE start: integer):\n"
        "\t\tBIND start TO SELF.total\n"
        "\tEND CONSTRUCTOR\n\n"
        "\tPUBLIC FUNCTION add(MUTABLE VALUE SELF: SELF, "
        "IMMUTABLE VALUE amount: integer) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tBIND SELF.total + amount TO SELF.total\n"
        "\tEND FUNCTION add\n\n"
        "\tPUBLIC FUNCTION total(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\t\tRETURN SELF.total\n"
        "\tEND FUNCTION total\n"
        "END CLASS Accumulator\n\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE acc: Accumulator = NEW "
        "Accumulator(start: 5)\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: Accumulator = acc\n"
        "\talias.add(7)\n"
        "\tprint(acc.total())\n"
        "\tprint(alias.total())\n"
        "END FUNCTION main\n",
        1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("12\n12\n", result.output);
}
