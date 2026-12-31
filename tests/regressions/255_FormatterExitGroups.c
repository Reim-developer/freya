#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/tools.h"
#include "unity.h"

/* Regression: the canonical blank-line layout has no
   author-blank escape inside a variable-declaration group
   and treats every exit statement like RETURN. An author
   blank line between consecutive variable declarations is
   removed, including around a standalone comment between
   them, and no blank line stands between a standalone
   comment and the statement it introduces. YIELD, BREAK,
   and CONTINUE each stand apart from a preceding simple
   statement, while an exit directly after an opener stays
   attached to it. The teeth are exact formatted text and
   idempotence. */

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

void test_regression_255_formatter_exit_groups(void) {
    /* Author blank lines inside one declaration group, and
       between a standalone comment and its statement, are
       not canonical and are removed. */
    format_exact(
        "PRIVATE FUNCTION pair(IMMUTABLE VALUE start: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE first: integer = start\n"
        "\n"
        "\n"
        "\t/* The second value derives from the first. */\n"
        "\n"
        "\tIMMUTABLE VALUE VARIABLE second: integer = first + 1\n"
        "\n"
        "\tIMMUTABLE VALUE VARIABLE third: integer = second + 1\n"
        "\tRETURN third\n"
        "END FUNCTION pair\n",
        "PRIVATE FUNCTION pair(IMMUTABLE VALUE start: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE first: integer = start\n"
        "\t/* The second value derives from the first. */\n"
        "\tIMMUTABLE VALUE VARIABLE second: integer = first + 1\n"
        "\tIMMUTABLE VALUE VARIABLE third: integer = second + 1\n"
        "\n"
        "\tRETURN third\n"
        "END FUNCTION pair\n");

    /* BREAK and CONTINUE stand apart from the simple
       statement before them; directly after an opener they
       do not. */
    format_exact(
        "PRIVATE FUNCTION scan(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE seen: integer = 0\n"
        "\n"
        "\tWHILE seen LESS THAN limit:\n"
        "\t\tBIND seen + 1 TO seen\n"
        "\t\tIF seen EQUAL 2:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\n"
        "\t\tprint(seen)\n"
        "\t\t/* Enough. */\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\n"
        "\tRETURN seen\n"
        "END FUNCTION scan\n",
        "PRIVATE FUNCTION scan(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE seen: integer = 0\n"
        "\n"
        "\tWHILE seen LESS THAN limit:\n"
        "\t\tBIND seen + 1 TO seen\n"
        "\n"
        "\t\tIF seen EQUAL 2:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\n"
        "\t\tprint(seen)\n"
        "\n"
        "\t\t/* Enough. */\n"
        "\t\tBREAK\n"
        "\tEND\n"
        "\n"
        "\tRETURN seen\n"
        "END FUNCTION scan\n");

    /* YIELD stands apart from the assignment before it and
       from the declaration group before that, and stays
       attached to its opener when it is the first
       statement in the body. */
    format_exact(
        "PRIVATE GENERATOR FUNCTION count(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tMUTABLE VALUE VARIABLE current: integer = 0\n"
        "\tWHILE current LESS THAN limit:\n"
        "\t\tBIND current + 1 TO current\n"
        "\t\tYIELD current\n"
        "\tEND\n"
        "\tYIELD current\n"
        "END FUNCTION count\n",
        "PRIVATE GENERATOR FUNCTION count(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tMUTABLE VALUE VARIABLE current: integer = 0\n"
        "\n"
        "\tWHILE current LESS THAN limit:\n"
        "\t\tBIND current + 1 TO current\n"
        "\n"
        "\t\tYIELD current\n"
        "\tEND\n"
        "\n"
        "\tYIELD current\n"
        "END FUNCTION count\n");
}
