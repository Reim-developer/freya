#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: binding mutability and value/reference kind
   were partly implicit. A plain VARIABLE, parameter, field,
   loop, pattern, or capture silently chose immutable value,
   MUTABLE alone chose mutable value, REFERENCE alone chose
   immutable reference, and AUTO CAPTURE hid the capture
   modes entirely. Every binding now declares MUTABLE or
   IMMUTABLE, then VALUE or REFERENCE, in that order, with
   no default and no migration hint. The teeth are behavior:
   one program exercising every binding position with its
   written mode, and plain rejection of missing, reversed,
   conflicting, and automatic forms at each position. */

static void expect_rejected(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, source);
    TEST_ASSERT_NULL_MESSAGE(
        strstr(result.diagnostics, "write 'AUTO CAPTURE'"),
        result.diagnostics);
}

void test_regression_224_explicit_binding_modes(void) {
    RunResult valid = run_source(
        "PRIVATE IMMUTABLE VALUE CONSTANT LIMIT: integer = 40\n"
        "PUBLIC ANNOTATION Route(target = FUNCTION, "
        "retention = runtime, repeatable = FALSE):\n"
        "\tIMMUTABLE VALUE path: string\n"
        "END ANNOTATION Route\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "IMPLEMENT Point:\n"
        "\tPUBLIC FUNCTION sum(IMMUTABLE VALUE SELF: Point) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.x + SELF.y\n"
        "\tEND FUNCTION sum\n"
        "END IMPLEMENT Point\n"
        "PRIVATE CLASS Box:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC PROPERTY doubled: IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n * 2\n"
        "\tEND PROPERTY doubled\n"
        "\tPUBLIC PROPERTY doubled SET(IMMUTABLE VALUE value: "
        "integer):\n"
        "\t\tBIND value TO SELF.n\n"
        "\tEND PROPERTY doubled\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION bump(MUTABLE REFERENCE value: integer, "
        "IMMUTABLE VALUE amount: integer) RETURNS IMMUTABLE "
        "VALUE integer:\n"
        "\tBIND value + amount TO value\n"
        "\tRETURN value\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = LIMIT\n"
        "\tIMMUTABLE REFERENCE VARIABLE alias: integer = total\n"
        "\tMUTABLE REFERENCE VARIABLE cursor: integer = total\n"
        "\tprint(bump(cursor, 2))\n"
        "\tprint(alias)\n"
        "\tVARIABLE (IMMUTABLE VALUE first: integer, "
        "MUTABLE VALUE second: integer, _) = (3, 4, 5)\n"
        "\tBIND second + first TO second\n"
        "\tprint(second)\n"
        "\tMUTABLE VALUE VARIABLE point: Point = NEW Point(x: 10, "
        "y: 20)\n"
        "\tBIND 21 TO point.y\n"
        "\tprint(point.sum())\n"
        "\tMUTABLE VALUE VARIABLE box: Box = NEW Box(6)\n"
        "\tBIND 7 TO box.doubled\n"
        "\tprint(box.doubled)\n"
        "\tIMMUTABLE VALUE VARIABLE apply: Function(IMMUTABLE "
        "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer THEN x + 1\n"
        "\tprint(apply(total))\n"
        "\tMUTABLE VALUE VARIABLE seen: integer = 0\n"
        "\tFOR MUTABLE VALUE item: integer IN 1..4:\n"
        "\t\tBIND item + 10 TO item\n"
        "\t\tBIND seen + item TO seen\n"
        "\tEND\n"
        "\tprint(seen)\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = "
        "Some(9)\n"
        "\tprint(MATCH maybe { CASE Some(MUTABLE VALUE inner) "
        "THEN inner + 1, CASE None THEN 0 })\n"
        "\tprint(MATCH point { CASE Point { x: IMMUTABLE VALUE "
        "px, y: IMMUTABLE VALUE py } THEN px + py })\n"
        "\tIMMUTABLE VALUE VARIABLE add: Function(IMMUTABLE "
        "VALUE integer) RETURNS IMMUTABLE VALUE integer = "
        "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE total "
        "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer THEN x + total\n"
        "\tprint(add(1))\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer "
        "= NEW Channel OF integer(capacity: 1)\n"
        "\tchannel.send(12)\n"
        "\tSELECT:\n"
        "\t\tCASE MUTABLE VALUE received = channel.recv():\n"
        "\t\t\tprint(received.value_or(0) + 1)\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(-1)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");
    static const char *const rejected[] = {
        /* Missing mode at each binding position. */
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tVARIABLE x: integer = 1\n\tprint(x)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION f(x: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n\tRETURN x\nEND FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1))\nEND FUNCTION main\n",
        "PRIVATE STRUCTURE P:\n\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE P\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS integer:\n\tRETURN 1\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tFOR i: integer IN 0..2:\n\t\tprint(i)\n\tEND\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(MATCH Some(1) { CASE Some(x) THEN x, "
        "CASE None THEN 0 })\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE "
        "total () RETURNS IMMUTABLE VALUE integer THEN total\n"
        "\tprint(f())\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION AUTO "
        "CAPTURE () RETURNS IMMUTABLE VALUE integer THEN total\n"
        "\tprint(f())\nEND FUNCTION main\n",
        /* Reversed and conflicting modes. */
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tVALUE MUTABLE VARIABLE x: integer = 1\n\tprint(x)\n"
        "END FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE IMMUTABLE VALUE VARIABLE x: integer = 1\n"
        "\tprint(x)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS MUTABLE VALUE integer:\n"
        "\tRETURN 1\nEND FUNCTION main\n",
        /* Capture mode must match the outer binding. */
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE "
        "IMMUTABLE VALUE total () RETURNS IMMUTABLE VALUE "
        "integer THEN total\n"
        "\tprint(f())\nEND FUNCTION main\n",
        /* Immutable value field rejects assignment. */
        "PRIVATE STRUCTURE P:\n\tPUBLIC IMMUTABLE VALUE FIELD x: "
        "integer\nEND STRUCTURE P\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE p: P = NEW P(x: 1)\n"
        "\tBIND 2 TO p.x\n\tprint(p.x)\nEND FUNCTION main\n",
        /* Function type parameters carry modes too. */
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(integer) RETURNS "
        "IMMUTABLE VALUE integer = ANONYMOUS FUNCTION "
        "(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer THEN x\n"
        "\tprint(f(1))\nEND FUNCTION main\n",
    };
    size_t i;

    TEST_ASSERT_EQUAL_INT_MESSAGE(0, valid.status,
                                  valid.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "42\n42\n7\n31\n14\n43\n36\n10\n31\n43\n13\n",
        valid.output);
    for (i = 0; i < sizeof rejected / sizeof rejected[0]; i++) {
        expect_rejected(rejected[i]);
    }
}
