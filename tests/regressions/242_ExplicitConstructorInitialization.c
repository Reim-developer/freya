#include <stdio.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: constructor initialization was hidden magic. A
   constructor parameter whose name matched a field assigned
   that field by itself, and a field without a matching
   parameter took a zero value, including a fresh wrapped
   zero cell for a reference field. Initialization is now
   explicit: a field initializer after the field type, or a
   direct BIND to SELF.field on every constructor path. The
   teeth are behavior: the old auto-assign and zero-fill
   programs are plain errors naming the class and field,
   and the explicit forms produce the initialized values in
   the VM and the JIT. */

static const char *main_prints_one =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(1)\n"
    "END FUNCTION main\n";

static void expect_uninitialized(const char *source,
                                 const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    /* No migration hint for the removed magic. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
}

void test_regression_242_explicit_constructor_initialization(void) {
    /* A matching parameter assigns nothing by itself. */
    expect_uninitialized(
        "PRIVATE CLASS Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE count: integer)\n"
        "END CLASS Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(NEW Counter(7).count)\n"
        "END FUNCTION main\n",
        "constructor of class 'Counter' does not initialize "
        "field(s) 'count' on every path");

    /* No zero value for any field kind: scalar, string,
       collection, Maybe, enumeration, reference, dynamic,
       and function fields all require initialization. */
    static const char *field_types[] = {
        "integer",
        "float",
        "boolean",
        "character",
        "string",
        "ARRAY OF integer",
        "Map OF string TO integer",
        "Set OF integer",
        "Maybe OF integer",
        ("Function(IMMUTABLE VALUE integer) RETURNS "
         "IMMUTABLE VALUE integer"),
    };
    for (size_t i = 0;
         i < sizeof field_types / sizeof field_types[0]; i++) {
        char source[1024];
        snprintf(source, sizeof source,
                 "PRIVATE CLASS A:\n"
                 "\tPUBLIC MUTABLE VALUE FIELD x: %s\n"
                 "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE x: %s)\n"
                 "END CLASS A\n"
                 "%s",
                 field_types[i], field_types[i],
                 main_prints_one);
        expect_uninitialized(
            source,
            "constructor of class 'A' does not initialize "
            "field(s) 'x' on every path");
    }
    expect_uninitialized(
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tPoint\n"
        "END ENUMERATION Shape\n"
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD s: Shape\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE s: Shape)\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not initialize field(s) 's'");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF A\n"
        "\tPUBLIC CONSTRUCTOR()\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not initialize field(s) 'next'");
    expect_uninitialized(
        "PRIVATE TRAIT Named:\n"
        "\tPUBLIC FUNCTION name(IMMUTABLE VALUE SELF: SELF) "
        "RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Named\n"
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD shown: SHARED DYNAMIC Named\n"
        "\tPUBLIC CONSTRUCTOR()\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not initialize field(s) 'shown'");

    /* Explicit forms: initializer, direct BIND, branch and
       match definite assignment, mutable reassignment, and
       a bodyless constructor when every field has an
       initializer. Initializers run in declaration order
       before the body and build fresh collections. */
    const char *valid =
        "PRIVATE FUNCTION first() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tprint(\"first\")\n"
        "\tRETURN 1\n"
        "END FUNCTION first\n"
        "PRIVATE FUNCTION second() RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tprint(\"second\")\n"
        "\tRETURN 2\n"
        "END FUNCTION second\n"
        "PRIVATE CLASS Ordered:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer = first()\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer = second()\n"
        "\tPUBLIC CONSTRUCTOR():\n"
        "\t\tprint(\"body\")\n"
        "\t\tBIND SELF.x + SELF.y TO SELF.x\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Ordered\n"
        "PRIVATE CLASS Branched:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE flag: boolean):\n"
        "\t\tIF flag:\n"
        "\t\t\tBIND 1 TO SELF.x\n"
        "\t\tELSE:\n"
        "\t\t\tBIND 2 TO SELF.x\n"
        "\t\tEND\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Branched\n"
        "PRIVATE CLASS Matched:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE m: Maybe OF "
        "integer):\n"
        "\t\tMATCH m:\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE v):\n"
        "\t\t\t\tBIND v TO SELF.x\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tBIND 0 TO SELF.x\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Matched\n"
        "PRIVATE CLASS Fresh:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer "
        "= ARRAY 0 END\n"
        "\tPUBLIC CONSTRUCTOR()\n"
        "END CLASS Fresh\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ordered: Ordered = "
        "NEW Ordered()\n"
        "\tprint(ordered.x)\n"
        "\tprint(NEW Branched(TRUE).x)\n"
        "\tprint(NEW Branched(FALSE).x)\n"
        "\tprint(NEW Matched(Some(3)).x)\n"
        "\tprint(NEW Matched(None).x)\n"
        "\tMUTABLE VALUE VARIABLE a: Fresh = NEW Fresh()\n"
        "\tMUTABLE VALUE VARIABLE b: Fresh = NEW Fresh()\n"
        "\tBIND 99 TO a.items AT 0\n"
        "\tprint(a.items AT 0)\n"
        "\tprint(b.items AT 0)\n"
        "END FUNCTION main\n";
    const char *valid_output =
        "first\nsecond\nbody\n3\n1\n2\n3\n0\n99\n0\n";
    expect_output(valid, valid_output);
    /* VM and immediate-JIT parity on the same program. */
    RunResult vm = run_source_options(valid, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(valid_output, vm.output);
    RunResult jit = run_source_options(valid, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(valid_output, jit.output);

    /* Definite assignment rejects a conditional or loop
       assignment, a read before initialization, and
       assignment through a property or an alias. */
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE flag: boolean):\n"
        "\t\tIF flag:\n"
        "\t\t\tBIND 1 TO SELF.x\n"
        "\t\tEND\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not initialize field(s) 'x' on every path");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC CONSTRUCTOR():\n"
        "\t\tWHILE TRUE:\n"
        "\t\t\tBIND 1 TO SELF.x\n"
        "\t\t\tBREAK\n"
        "\t\tEND\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not initialize field(s) 'x' on every path");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "\tPUBLIC CONSTRUCTOR():\n"
        "\t\tBIND SELF.x TO SELF.y\n"
        "\t\tBIND 1 TO SELF.x\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "field 'x' of class 'A' cannot be read before it is "
        "initialized");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPRIVATE MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC PROPERTY value SET(IMMUTABLE VALUE v: "
        "integer):\n"
        "\t\tBIND v TO SELF.x\n"
        "\tEND PROPERTY value\n"
        "\tPUBLIC CONSTRUCTOR():\n"
        "\t\tBIND 1 TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "SELF cannot be read before every field of class 'A' "
        "is initialized");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC CONSTRUCTOR():\n"
        "\t\tDO NOTHING\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "does not initialize field(s) 'x' on every path");

    /* An immutable field is initialized once: an initializer
       counts, and a second assignment on any path errors. */
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD x: integer = 1\n"
        "\tPUBLIC CONSTRUCTOR():\n"
        "\t\tBIND 2 TO SELF.x\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "immutable field 'x' of class 'A' may already be "
        "initialized");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC IMMUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE flag: boolean):\n"
        "\t\tIF flag:\n"
        "\t\t\tBIND 1 TO SELF.x\n"
        "\t\tELSE:\n"
        "\t\t\tBIND 2 TO SELF.x\n"
        "\t\tEND\n"
        "\t\tBIND 3 TO SELF.x\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "immutable field 'x' of class 'A' may already be "
        "initialized");

    /* Named construction may omit an initializer field;
       positional construction supplies every field. Private
       fields keep their construction visibility. */
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer = 1\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer = 2\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(NEW Point(y: 20).x)\n"
        "\tprint(NEW Point().x + NEW Point().y)\n"
        "\tprint(NEW Point(10, 20).y)\n"
        "END FUNCTION main\n",
        "1\n3\n20\n");
    expect_uninitialized(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer = 1\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer = 2\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(NEW Point(10).y)\n"
        "END FUNCTION main\n",
        "construction is missing field 'y'");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPRIVATE MUTABLE VALUE FIELD x: integer = 1\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer = 2\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(NEW A(y: 5).y)\n"
        "END FUNCTION main\n",
        "has private fields and no constructor");

    /* Generic classes, reference fields, and initializer
       scope: SELF and constructor parameters are not in
       scope, constants are. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE IMMUTABLE VALUE CONSTANT LIMIT: integer = 40\n"
        "PRIVATE GENERIC CLASS Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF T = "
        "ARRAY END\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "\tPUBLIC MUTABLE VALUE FIELD limit: integer = "
        "LIMIT + 2\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: T):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Box\n"
        "PRIVATE CLASS Holder:\n"
        "\tPUBLIC IMMUTABLE REFERENCE FIELD x: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE REFERENCE x: integer):\n"
        "\t\tBIND x TO SELF.x\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Holder\n"
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node "
        "= None\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF string = "
        "NEW Box OF string(\"hi\")\n"
        "\tprint(box.value)\n"
        "\tprint(len(box.items))\n"
        "\tprint(box.limit)\n"
        "\tMUTABLE VALUE VARIABLE v: integer = 41\n"
        "\tMUTABLE VALUE VARIABLE holder: Holder = "
        "NEW Holder(v)\n"
        "\tBIND 42 TO v\n"
        "\tprint(holder.x)\n"
        "\tMUTABLE VALUE VARIABLE node: Node = "
        "NEW Node(value: 9)\n"
        "\tMATCH node.next:\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"fresh\")\n"
        "\t\tEND\n"
        "\t\tCASE Some(IMMUTABLE VALUE m):\n"
        "\t\t\tprint(m.value)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "hi\n0\n42\n42\nfresh\n");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer = SELF.x\n"
        "\tPUBLIC CONSTRUCTOR()\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "field initializer for 'x' of 'A' cannot reference "
        "SELF");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer = seed\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE seed: integer):\n"
        "\t\tDO NOTHING\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unknown variable 'seed'");
    expect_uninitialized(
        "PRIVATE CLASS A:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: float = 1\n"
        "\tPUBLIC CONSTRUCTOR()\n"
        "END CLASS A\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "field initializer type mismatch: expected float, "
        "found integer");
}
