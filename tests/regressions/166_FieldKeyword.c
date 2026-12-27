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
        "private structure Counter:\n"
        "\tpublic field count: integer\n"
        "\tprivate mutable field name: string\n"
        "\tpublic reference field next: Option<Counter>\n"
        "\tpublic mutable reference field previous: Option<Counter>\n"
        "end\n"
        "private enumeration Shape:\n"
        "\tCircle(float)\n"
        "end\n"
        "private class Account:\n"
        "\tprivate field balance: integer\n"
        "\tpublic constructor(balance: integer):\n"
        "\t\tself.balance = balance\n"
        "\tend\n"
        "\tpublic property doubled: integer:\n"
        "\t\treturn self.balance * 2\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable account: Account = new Account(balance: 21)\n"
        "\tprint(account.doubled)\n"
        "end\n",
        "42\n");

    expect_rejected_plain(
        "private structure Point:\n"
        "\tpublic x: integer\n"
        "end\n");
    expect_rejected_plain(
        "private class Account:\n"
        "\tprivate balance: integer\n"
        "end\n");
    expect_rejected_plain(
        "public field x: integer\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tfield x: integer = 1\n"
        "\tprint(x)\n"
        "end\n");
}
