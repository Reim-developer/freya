#include "unity.h"
#include "../test_util.h"

/* Regression: the explicit surface names its empties and its
   closings. An intentionally empty body is the DO NOTHING
   statement; a named block closes END KIND name (END
   CONSTRUCTOR takes no name); annotations live in an
   ANNOTATIONS block with AND-led entries; the empty string
   is EMPTY STRING and typed empties are EMPTY ARRAY OF T,
   EMPTY MAP OF K TO V, and EMPTY SET OF T; the optional
   type is Maybe OF T with Some and None unchanged. The old
   spellings (empty body, bare END on a named block, the @
   annotation form, the empty string literal, and Option)
   are plain errors with no migration hint. */

static void expect_rejected_plain(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["),
        result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_170_explicit_empty_named_ends(void) {
    expect_output(
        "ANNOTATIONS\n"
        "\tmust_use()\n"
        "\tAND inline()\n"
        "END\n"
        "PRIVATE FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 42\n"
        "END FUNCTION answer\n"
        "PRIVATE CLASS Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE count: integer):\n"
        "\t\tBIND count TO SELF.count\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION reset(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE void:\n"
        "\t\tDO NOTHING\n"
        "\tEND FUNCTION reset\n"
        "END CLASS Counter\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tUnit\n"
        "END ENUMERATION Shape\n"
        "PRIVATE TRAIT Named:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "IMPLEMENT Named FOR Point:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: Point) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"point\"\n"
        "\tEND FUNCTION name\n"
        "END IMPLEMENT Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE text: string = EMPTY STRING\n"
        "\tIMMUTABLE VALUE VARIABLE values: ARRAY OF integer = EMPTY ARRAY OF integer\n"
        "\tIMMUTABLE VALUE VARIABLE table: Map OF string TO integer = EMPTY MAP OF string TO integer\n"
        "\tIMMUTABLE VALUE VARIABLE names: Set OF string = EMPTY SET OF string\n"
        "\tIMMUTABLE VALUE VARIABLE found: Maybe OF (Result OF string AND string) = Some(Success(\"hi\"))\n"
        "\tprint(len(text) + len(values) + len(table) + len(names))\n"
        "\tprint(found.is_some())\n"
        "\tprint(answer())\n"
        "\tIF len(text) EQUAL 0:\n"
        "\t\tDO NOTHING\n"
        "\tELSE:\n"
        "\t\tprint(\"full\")\n"
        "\tEND\n"
        "\tWHILE FALSE:\n"
        "\t\tDO NOTHING\n"
        "\tEND\n"
        "\tMATCH text:\n"
        "\t\tCASE EMPTY STRING:\n"
        "\t\t\tDO NOTHING\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(\"full\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "0\ntrue\n42\n");

    /* Empty bodies without DO NOTHING are plain errors. */
    expect_rejected_plain(
        "PRIVATE FUNCTION noop() RETURNS IMMUTABLE VALUE void:\n"
        "END FUNCTION noop\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tnoop()\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIF TRUE:\n"
        "\tELSE:\n"
        "\t\tprint(1)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tWHILE FALSE:\n"
        "\tEND\n"
        "END FUNCTION main\n");

    /* Bare and mismatched closings are plain errors naming
       both positions. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION other\n");
    expect_rejected_plain(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END CLASS Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");

    /* The @ annotation form is a plain error. */
    expect_rejected_plain(
        "@must_use\n"
        "PRIVATE FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 42\n"
        "END FUNCTION answer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(answer())\n"
        "END FUNCTION main\n");

    /* The empty string literal and Option are plain errors;
       a non-empty literal is unchanged. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"\")\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Option OF string = None\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"hi\")\n"
        "END FUNCTION main\n",
        "hi\n");
}
