#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/tools.h"
#include "unity.h"

/* Regression: canonical blank lines separate logic groups
   inside a body, not only sibling declarations and completed
   blocks. A variable-declaration group stands apart from the
   simple statement before it and from the control header,
   assignment, or RETURN after it; a control header and a
   match arm stand apart from a preceding simple statement;
   and RETURN stands apart from what precedes it. No blank
   line is forced between consecutive variable declarations,
   after an opener, before END or ELSE, or between a
   standalone comment and the statement it introduces. The
   teeth are exact formatted text and idempotence. */

static void format_exact(const char *source,
                         const char *expected) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    char *formatted;
    char *again;
    freya_diag_init(&diags);
    formatted =
        freya_format_source(arena, source, strlen(source), &diags);
    TEST_ASSERT_NOT_NULL(formatted);
    TEST_ASSERT_EQUAL_STRING(expected, formatted);
    again =
        freya_format_source(arena, formatted, strlen(formatted),
                            &diags);
    TEST_ASSERT_NOT_NULL(again);
    TEST_ASSERT_EQUAL_STRING(formatted, again);
    free(again);
    free(formatted);
    freya_arena_free(arena);
}

void test_regression_253_formatter_blank_line_groups(void) {
    /* The reported shape: a declaration, then an IF with no
       separation, while the completed block already stood
       apart from the final RETURN. Consecutive declarations
       stay together; the group boundary and the RETURN
       boundary each gain exactly one blank line. */
    format_exact(
        "PRIVATE FUNCTION binary_search(IMMUTABLE VALUE xs: ARRAY OF integer, IMMUTABLE VALUE target: integer) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE at: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE found: boolean = FALSE\n"
        "\tIF at LESS THAN len(xs):\n"
        "\t\tRETURN Some(at)\n"
        "\tELSE:\n"
        "\t\tBIND TRUE TO found\n"
        "\tEND\n"
        "\tRETURN None\n"
        "END FUNCTION binary_search\n",
        "PRIVATE FUNCTION binary_search(IMMUTABLE VALUE xs: ARRAY OF integer,\n"
        "\tIMMUTABLE VALUE target: integer) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE at: integer = 0\n"
        "\tIMMUTABLE VALUE VARIABLE found: boolean = FALSE\n"
        "\n"
        "\tIF at LESS THAN len(xs):\n"
        "\t\tRETURN Some(at)\n"
        "\tELSE:\n"
        "\t\tBIND TRUE TO found\n"
        "\tEND\n"
        "\n"
        "\tRETURN None\n"
        "END FUNCTION binary_search\n");

    /* A new declaration group after a simple statement, an
       assignment after the group, and a control header after
       the assignment are three separate groups. */
    format_exact(
        "PRIVATE FUNCTION count_down(IMMUTABLE VALUE start: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tprint(start)\n"
        "\tMUTABLE VALUE VARIABLE remaining: integer = start\n"
        "\tBIND remaining + 1 TO remaining\n"
        "\tWHILE remaining GREATER THAN 0:\n"
        "\t\tIMMUTABLE VALUE VARIABLE step: integer = 1\n"
        "\t\tBIND remaining - step TO remaining\n"
        "\tEND\n"
        "\tRETURN remaining\n"
        "END FUNCTION count_down\n",
        "PRIVATE FUNCTION count_down(IMMUTABLE VALUE start: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tprint(start)\n"
        "\n"
        "\tMUTABLE VALUE VARIABLE remaining: integer = start\n"
        "\n"
        "\tBIND remaining + 1 TO remaining\n"
        "\n"
        "\tWHILE remaining GREATER THAN 0:\n"
        "\t\tIMMUTABLE VALUE VARIABLE step: integer = 1\n"
        "\n"
        "\t\tBIND remaining - step TO remaining\n"
        "\tEND\n"
        "\n"
        "\tRETURN remaining\n"
        "END FUNCTION count_down\n");

    /* Match arms are groups: an arm after a simple statement
       stands apart, and a declaration inside an arm stands
       apart from its RETURN. The first arm follows the MATCH
       opener directly. */
    format_exact(
        "PRIVATE FUNCTION describe(IMMUTABLE VALUE value: Maybe OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMATCH value:\n"
        "\t\tCASE Some(IMMUTABLE VALUE found):\n"
        "\t\t\tIMMUTABLE VALUE VARIABLE doubled: integer = found * 2\n"
        "\t\t\tRETURN doubled\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tRETURN 0\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION describe\n",
        "PRIVATE FUNCTION describe(IMMUTABLE VALUE value: Maybe OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMATCH value:\n"
        "\t\tCASE Some(IMMUTABLE VALUE found):\n"
        "\t\t\tIMMUTABLE VALUE VARIABLE doubled: integer = found * 2\n"
        "\n"
        "\t\t\tRETURN doubled\n"
        "\t\tEND\n"
        "\n"
        "\t\tCASE None:\n"
        "\t\t\tRETURN 0\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION describe\n");

    /* A standalone comment introduces the statement after it:
       the group boundary stands before the comment, never
       between the comment and its statement, even when that
       statement is a RETURN. */
    format_exact(
        "PRIVATE FUNCTION classify(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE doubled: integer = value * 2\n"
        "\t/* The sign decides the result. */\n"
        "\tIF doubled GREATER THAN 0:\n"
        "\t\tRETURN 1\n"
        "\tEND\n"
        "\t/* Zero and below fall through. */\n"
        "\tRETURN 0\n"
        "END FUNCTION classify\n",
        "PRIVATE FUNCTION classify(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE doubled: integer = value * 2\n"
        "\n"
        "\t/* The sign decides the result. */\n"
        "\tIF doubled GREATER THAN 0:\n"
        "\t\tRETURN 1\n"
        "\tEND\n"
        "\n"
        "\t/* Zero and below fall through. */\n"
        "\tRETURN 0\n"
        "END FUNCTION classify\n");
}
