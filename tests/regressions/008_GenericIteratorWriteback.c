#include "../test_util.h"
#include "unity.h"

/* Regression: a monomorphized generic iterator method lost its
   is_method flag, so return released self before the VM could write
   the advanced state back to the receiver variable. */
void test_regression_008_generic_iterator_writeback(void) {
    RunResult result = run_source(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC STRUCTURE Repeat WHERE T: typing::AnyType:\n"
        "\tPUBLIC FIELD value: T\n"
        "\tPUBLIC FIELD remaining: integer\n"
        "END STRUCTURE Repeat\n"
        "GENERIC IMPLEMENT Iterator OF T FOR Repeat OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VARIABLE SELF: Repeat OF T) RETURNS Maybe OF T:\n"
        "\t\tIF SELF.remaining LESS THAN OR EQUAL 0:\n"
        "\t\t\tRETURN None\n"
        "\t\tEND\n"
        "\t\tBIND SELF.remaining - 1 TO SELF.remaining\n"
        "\t\tRETURN Some(SELF.value)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Repeat\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tMUTABLE VARIABLE repeat: Repeat OF string = NEW Repeat OF string( value: \"go\", remaining: 2 )\n"
        "\tFOR word: string IN repeat:\n"
        "\t\tprint(word)\n"
        "\tEND\n"
        "\tprint(repeat.remaining)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("go\ngo\n0\n", result.output);
}
