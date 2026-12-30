#include "unity.h"
#include "../test_util.h"

/* Regression: a binding named after an enumeration variant
   must declare the shadow with SHADOW. The variants are
   those of enumerations declared in the same module and
   the builtin variants. Local variables, parameters, loop
   variables, and pattern bindings are all governed; with
   SHADOW the name reads as the binding, the variant stays
   available qualified, and scope exit restores the variant.
   Without SHADOW the error names the variant. On the
   previous surface a bare binding was accepted and SHADOW
   on it was rejected as shadowing nothing, and a binding
   named Some could not be read at all. */

static void expect_shadow_variant_error(const char *source,
                                        const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "E0306"),
        result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

#define SHAPE_HEAD                                                 \
    "PRIVATE ENUMERATION Shape:\n"                                 \
    "\tCircle(float)\n"                                            \
    "\tPoint\n"                                                    \
    "END ENUMERATION Shape\n"

void test_regression_181_shadow_enum_variant(void) {
    expect_output(
        SHAPE_HEAD
        "PRIVATE FUNCTION probe(IMMUTABLE VALUE SHADOW Circle: integer, "
        "IMMUTABLE VALUE SHADOW Point: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN Circle + Point\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(probe(1, 2))\n"
        "\tIMMUTABLE VALUE SHADOW VARIABLE Circle: integer = 10\n"
        "\tprint(Circle)\n"
        "\tFOR IMMUTABLE VALUE SHADOW Circle: integer IN ARRAY 3, 4 END:\n"
        "\t\tprint(Circle)\n"
        "\tEND\n"
        "\tprint(Circle)\n"
        "\tIMMUTABLE VALUE VARIABLE shape: Shape = Shape::Circle(2.0)\n"
        "\tMATCH shape:\n"
        "\t\tCASE Circle(IMMUTABLE VALUE SHADOW Circle):\n"
        "\t\t\tprint(Circle)\n"
        "\t\tEND\n"
        "\t\tCASE Point:\n"
        "\t\t\tprint(0.0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE SHADOW VARIABLE Some: integer = 5\n"
        "\tprint(Some)\n"
        "\tIMMUTABLE VALUE SHADOW VARIABLE None: integer = 6\n"
        "\tprint(None)\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Maybe::Some(7)\n"
        "\tprint(maybe.value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE absent: Maybe OF integer = Maybe::None\n"
        "\tprint(absent.value_or(8))\n"
        "\tIMMUTABLE VALUE SHADOW VARIABLE String: integer = 9\n"
        "\tprint(String)\n"
        "END FUNCTION main\n",
        "3\n10\n3\n4\n10\n2\n5\n6\n7\n8\n9\n");

    /* A shadowed builtin variant binding assigns, calls,
       and destructures like any other binding. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE SHADOW VARIABLE Some: integer = 1\n"
        "\tBIND 6 TO Some\n"
        "\tprint(Some)\n"
        "\tIMMUTABLE VALUE SHADOW VARIABLE Success: Function(IMMUTABLE VALUE integer) "
        "RETURNS IMMUTABLE VALUE integer =\n"
        "\t\tANONYMOUS FUNCTION (IMMUTABLE VALUE SHADOW Some: integer) "
        "RETURNS IMMUTABLE VALUE integer THEN Some + 1\n"
        "\tprint(Success(41))\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, integer) = (3, 4)\n"
        "\tVARIABLE (IMMUTABLE VALUE SHADOW None: integer, IMMUTABLE VALUE other: integer) "
        "= pair\n"
        "\tprint(None + other)\n"
        "END FUNCTION main\n",
        "6\n42\n7\n");

    /* Scope exit restores the builtin variant. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE Some: integer = 5\n"
        "\t\tprint(Some)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(7)\n"
        "\tprint(maybe.value_or(0))\n"
        "END FUNCTION main\n",
        "5\n7\n");

    /* Every binding form without SHADOW names the variant. */
    expect_shadow_variant_error(
        SHAPE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE Circle: integer = 1\n"
        "\tprint(Circle)\n"
        "END FUNCTION main\n",
        "'Circle' shadows the enumeration variant "
        "'Shape::Circle'");
    expect_shadow_variant_error(
        SHAPE_HEAD
        "PRIVATE FUNCTION probe(IMMUTABLE VALUE Point: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN Point\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(probe(1))\n"
        "END FUNCTION main\n",
        "'Point' shadows the enumeration variant "
        "'Shape::Point'");
    expect_shadow_variant_error(
        SHAPE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tFOR IMMUTABLE VALUE Circle: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(Circle)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "'Circle' shadows the enumeration variant "
        "'Shape::Circle'");
    expect_shadow_variant_error(
        SHAPE_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE shape: Shape = Shape::Circle(2.0)\n"
        "\tMATCH shape:\n"
        "\t\tCASE Circle(Circle):\n"
        "\t\t\tprint(Circle)\n"
        "\t\tEND\n"
        "\t\tCASE Point:\n"
        "\t\t\tprint(0.0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "'Circle' shadows the enumeration variant "
        "'Shape::Circle'");
    expect_shadow_variant_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE Some: integer = 1\n"
        "\tprint(Some)\n"
        "END FUNCTION main\n",
        "'Some' shadows the builtin enumeration variant "
        "'Maybe::Some'");
    expect_shadow_variant_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF integer = Some(1)\n"
        "\tMATCH maybe:\n"
        "\t\tCASE Some(Some):\n"
        "\t\t\tprint(Some)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "'Some' shadows the builtin enumeration variant "
        "'Maybe::Some'");
    expect_shadow_variant_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE String: integer = 1\n"
        "\tprint(String)\n"
        "END FUNCTION main\n",
        "'String' shadows the builtin enumeration variant "
        "'JsonValue::String'");

    /* SHADOW on a name that shadows no variant and nothing
       else is still an error. */
    expect_shadow_variant_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE SHADOW VARIABLE Plain: integer = 1\n"
        "\tprint(Plain)\n"
        "END FUNCTION main\n",
        "'Plain' does not shadow any visible binding");
}
