#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freya/tools.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: the canonical layout aligns a block END with
   its opener at every depth, and separates declarations,
   attached COMMENT and
   ANNOTATIONS prefixes, completed blocks, and COMMENT
   sections with one blank line. A COMMENT block indents its
   sections one tab, keeps content at the section indent so
   OUTPUT stays exact, and closes each section aligned
   with its header. The teeth are exact formatted text,
   idempotence, a formatted example whose OUTPUT still
   matches, and freya doc output with no leaked tab. */

static char *format_exact(const char *source,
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
    freya_arena_free(arena);
    return formatted;
}

void test_regression_243_formatter_end_indent(void) {
    char *formatted = format_exact(
        "COMMENT\n"
        "DESCRIPTION\n"
        "Adds two integers.\n"
        "END DESCRIPTION\n"
        "EXAMPLE\n"
        "print(add(2, 3))\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        "5\n"
        "END OUTPUT\n"
        "END COMMENT\n"
        "PUBLIC FUNCTION add(IMMUTABLE VALUE a: integer, "
        "IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "RETURN a + b\n"
        "END FUNCTION add\n"
        "PUBLIC STRUCTURE Point:\n"
        "\tCOMMENT\n"
        "\tDESCRIPTION\n"
        "\tThe horizontal coordinate.\n"
        "\tEND DESCRIPTION\n"
        "\tEXAMPLE\n"
        "\tprint(NEW Point(x: 1).x)\n"
        "\tEND EXAMPLE\n"
        "\tOUTPUT\n"
        "\t1\n"
        "\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "IF TRUE:\n"
        "print(add(1, 2))\n"
        "\t  ELSE:\n"
        "print(9)\n"
        "\t  END\n"
        "print(0)\n"
        "END FUNCTION main\n",
        "COMMENT\n"
        "\tDESCRIPTION\n"
        "\tAdds two integers.\n"
        "\tEND DESCRIPTION\n"
        "\n"
        "\tEXAMPLE\n"
        "\tprint(add(2, 3))\n"
        "\tEND EXAMPLE\n"
        "\n"
        "\tOUTPUT\n"
        "\t5\n"
        "\tEND OUTPUT\n"
        "END COMMENT\n"
        "PUBLIC FUNCTION add(IMMUTABLE VALUE a: integer,\n"
        "\tIMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n"
        "\n"
        "PUBLIC STRUCTURE Point:\n"
        "\tCOMMENT\n"
        "\t\tDESCRIPTION\n"
        "\t\tThe horizontal coordinate.\n"
        "\t\tEND DESCRIPTION\n"
        "\n"
        "\t\tEXAMPLE\n"
        "\t\tprint(NEW Point(x: 1).x)\n"
        "\t\tEND EXAMPLE\n"
        "\n"
        "\t\tOUTPUT\n"
        "\t\t1\n"
        "\t\tEND OUTPUT\n"
        "\tEND COMMENT\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIF TRUE:\n"
        "\t\tprint(add(1, 2))\n"
        "\tELSE:\n"
        "\t\tprint(9)\n"
        "\tEND\n"
        "\n"
        "\tprint(0)\n"
        "END FUNCTION main\n");

    /* The formatted EXAMPLE and OUTPUT sections still agree:
       blank separators sit between sections, never inside
       OUTPUT, and content dedent preserves the payload. */
    {
        RunResult result = run_source(formatted);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("3\n0\n", result.output);
    }

    /* freya doc strips the section indent, so no description,
       example, or Results line leaks a leading tab. */
    {
        const char *path = "regression_243_doc.frey";
        FILE *file = fopen(path, "wb");
        FILE *out = tmpfile();
        FILE *err = tmpfile();
        char *argv[] = {(char *)"freya", (char *)"doc",
                        (char *)path, NULL};
        char page[8192];
        long size;
        size_t got;
        TEST_ASSERT_NOT_NULL(file);
        fputs(formatted, file);
        fclose(file);
        TEST_ASSERT_EQUAL_INT(
            0, freya_doc_command(3, argv, out, err));
        fflush(out);
        size = ftell(out);
        rewind(out);
        got = fread(page, 1,
                    (size_t)size < sizeof page - 1
                        ? (size_t)size
                        : sizeof page - 1,
                    out);
        page[got] = '\0';
        fclose(out);
        fclose(err);
        remove(path);
        TEST_ASSERT_NOT_NULL(
            strstr(page, "Adds two integers.\n"));
        TEST_ASSERT_NULL(strstr(page, "\tAdds two integers."));
        TEST_ASSERT_NOT_NULL(
            strstr(page, "The horizontal coordinate.\n"));
        TEST_ASSERT_NULL(
            strstr(page, "\tThe horizontal coordinate."));
        TEST_ASSERT_NOT_NULL(strstr(page, "print(add(2, 3))\n"));
        TEST_ASSERT_NULL(strstr(page, "\tprint(add(2, 3))"));
    }
    free(formatted);

    /* OUTPUT whitespace past the section indent is data: a
       leading space, a whitespace-only line, and a trailing
       blank line survive formatting exactly. */
    formatted = format_exact(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(1)\n"
        "END EXAMPLE\n"
        "OUTPUT\n"
        " 5\n"
        " \n"
        "\n"
        "END OUTPUT\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "print(1)\n"
        "END FUNCTION main\n",
        "COMMENT\n"
        "\tEXAMPLE\n"
        "\tprint(1)\n"
        "\tEND EXAMPLE\n"
        "\n"
        "\tOUTPUT\n"
        "\t 5\n"
        "\t \n"
        "\n"
        "\tEND OUTPUT\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    free(formatted);

    /* END IMPLEMENT ARRAY names a container receiver form;
       it does not open an array literal and swallow the
       following declarations. Bare and SHARED ARRAY, Map,
       and Set trait and inherent implements format
       idempotently beside an ordinary array literal. */
    formatted = format_exact(
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "IMPLEMENT Show FOR Map OF string TO integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF string TO integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"map\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Map\n"
        "IMPLEMENT Show FOR SHARED Set OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED Set OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"set\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Set\n"
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "GENERIC IMPLEMENT SHARED Map OF K TO V WHERE K: Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: SHARED Map OF K TO V) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 2\n"
        "\tEND FUNCTION tag\n"
        "END IMPLEMENT Map\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tprint(xs.show())\n"
        "END FUNCTION main\n",
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "\n"
        "IMPLEMENT Show FOR ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"bare\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "\n"
        "IMPLEMENT Show FOR SHARED ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"shared\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT ARRAY\n"
        "\n"
        "IMPLEMENT Show FOR Map OF string TO integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Map OF string TO integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"map\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Map\n"
        "\n"
        "IMPLEMENT Show FOR SHARED Set OF integer:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SHARED Set OF integer) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"set\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Set\n"
        "\n"
        "IMPLEMENT ARRAY OF integer:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION tag\n"
        "END IMPLEMENT ARRAY\n"
        "\n"
        "GENERIC IMPLEMENT SHARED Map OF K TO V WHERE K: Hash, V: typing::AnyType:\n"
        "\tPUBLIC FUNCTION tag(IMMUTABLE VALUE SELF: SHARED Map OF K TO V) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 2\n"
        "\tEND FUNCTION tag\n"
        "END IMPLEMENT Map\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\n"
        "\tprint(xs.show())\n"
        "END FUNCTION main\n");
    free(formatted);

    /* Nested blocks: every END and ELSE aligns with its own
       opener, however deep, a blank line separates the
       declaration group from the WHILE header, and a blank
       line separates the completed WHILE block from the
       next statement. */
    formatted = format_exact(
        "PRIVATE FUNCTION lower_bound(IMMUTABLE VALUE xs: ARRAY OF integer, IMMUTABLE VALUE target: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE low: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE high: integer = len(xs)\n"
        "\tWHILE low LESS THAN high:\n"
        "\t\tIMMUTABLE VALUE VARIABLE mid: integer = low + (high - low) / 2\n"
        "\t\tIF xs AT mid LESS THAN target:\n"
        "\t\t\tBIND mid + 1 TO low\n"
        "\t\t  ELSE:\n"
        "\t\t\tBIND mid TO high\n"
        "\t\t  END\n"
        "\t  END\n"
        "\tRETURN low\n"
        "END FUNCTION lower_bound\n",
        "PRIVATE FUNCTION lower_bound(IMMUTABLE VALUE xs: ARRAY OF integer,\n"
        "\tIMMUTABLE VALUE target: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE low: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE high: integer = len(xs)\n"
        "\n"
        "\tWHILE low LESS THAN high:\n"
        "\t\tIMMUTABLE VALUE VARIABLE mid: integer = low + (high - low) / 2\n"
        "\n"
        "\t\tIF xs AT mid LESS THAN target:\n"
        "\t\t\tBIND mid + 1 TO low\n"
        "\t\tELSE:\n"
        "\t\t\tBIND mid TO high\n"
        "\t\tEND\n"
        "\tEND\n"
        "\n"
        "\tRETURN low\n"
        "END FUNCTION lower_bound\n");
    free(formatted);
}
