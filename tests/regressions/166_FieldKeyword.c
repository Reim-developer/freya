#include "unity.h"
#include "../test_util.h"

/* Regression: storage members of a structure or class carry
   the field keyword, in modifier order visibility, mutable,
   reference, field. Enumeration variant payloads and
   property getters do not. A missing field keyword and a
   field declaration outside a structure or class are plain
   errors. On the previous surface the accepted program did
   not parse and the rejected programs ran. */

static void expect_rejected_plain(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, "error["),
                                 result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_166_field_keyword(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
        "\tPRIVATE MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC IMMUTABLE REFERENCE FIELD next: Maybe OF Counter\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD previous: Maybe OF Counter\n"
        "END STRUCTURE Counter\n"
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "END ENUMERATION Shape\n"
        "PRIVATE CLASS Account:\n"
        "\tPRIVATE MUTABLE VALUE FIELD balance: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE balance: integer):\n"
        "\t\tBIND balance TO SELF.balance\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC PROPERTY doubled:IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.balance * 2\n"
        "\tEND PROPERTY doubled\n"
        "END CLASS Account\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE account: Account = NEW Account(balance: 21)\n"
        "\tprint(account.doubled)\n"
        "END FUNCTION main\n",
        "42\n");

    expect_rejected_plain(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC x: integer\n"
        "END STRUCTURE Point\n");
    expect_rejected_plain(
        "PRIVATE CLASS Account:\n"
        "\tPRIVATE balance: integer\n"
        "END CLASS Account\n");
    expect_rejected_plain(
        "PUBLIC MUTABLE VALUE FIELD x: integer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tfield x: integer = 1\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
}
